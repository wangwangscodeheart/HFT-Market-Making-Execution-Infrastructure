#include "p03/journal_coordinator.hpp"
#include "p03/journal_format.hpp"
#include "p03/journal_admission.hpp"
#include <chrono>
#include <cstddef>
#include <filesystem>
#include <limits>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <sstream>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace p03 {
namespace {

constexpr std::uint16_t business_schema_version =
    static_cast<std::uint16_t>(business_journal_schema_version);

std::uint32_t canonical_crc32(const std::string& canonical) noexcept {
    return journal_crc32(std::span<const std::byte>(
        reinterpret_cast<const std::byte*>(canonical.data()), canonical.size()));
}

void wait_pause(std::chrono::steady_clock::time_point deadline,
                std::chrono::steady_clock::time_point spin_deadline) noexcept {
    const auto now = std::chrono::steady_clock::now();
    if (now >= deadline) return;
    if (now < spin_deadline) {
        std::this_thread::yield();
    } else {
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
}

bool covers(const JournalBatchBoundary& durable, const JournalBatchBoundary& required) noexcept {
    return durable.writer == required.writer &&
        durable.batch.value >= required.batch.value &&
        durable.last.value >= required.last.value;
}

} // namespace

struct JournalCoordinator::Impl {
    Impl(const CoreConfig& core_config, const CoordinatorConfig& coordinator_config)
        : core_(core_config),
          config_(core_config),
          scope_(core_.scope()),
          worker_config_(coordinator_config.worker_config),
          durable_wait_timeout_(coordinator_config.durable_wait_timeout),
          ack_wait_timeout_(coordinator_config.ack_wait_timeout),
          decision_wait_timeout_(coordinator_config.decision_wait_timeout),
          require_state_digest_per_step_(coordinator_config.require_state_digest_per_step),
          next_event_seq_(1),
          last_acknowledged_event_seq_(0),
          last_completed_event_seq_(0),
          last_state_digest_event_seq_(0),
          initial_canonical_crc32_(canonical_crc32(core_.canonical_state())),
          state_(CoordinatorState::Uninitialized),
          last_error_(CoordinatorError::None) {
        JournalIdentity identity = worker_config_.admission.writer;
        if (!identity.valid()) {
            // Deterministic identity derived only from the explicit CoreConfig so a
            // full replay reconstructs the same journal/writer facts.
            identity = JournalIdentity{
                JournalId{"p03.journal." + std::to_string(config_.instance)},
                WriterEpoch{1}};
        }
        worker_config_.admission.writer = identity;
        identity_ = identity;

        JournalFileHeader header = worker_config_.admission.header;
        if (header.journal != identity_.journal ||
            header.created_writer_epoch != identity_.writer_epoch ||
            validate_journal_file_header(header) != JournalFormatError::None) {
            header.journal = identity_.journal;
            header.created_writer_epoch = identity_.writer_epoch;
            header.max_record_payload = journal_max_record_payload;
            header.max_batch_bytes = journal_max_batch_bytes;
        }
        worker_config_.admission.header = header;
#ifdef P03_TESTING
        checkpoint_hook_ = coordinator_config.checkpoint_hook;
#endif
    }

    ~Impl() {
        if (worker_) {
            try {
                (void)worker_->stop();
            } catch (...) {
            }
        }
    }

    CoreLoop core_;
    const CoreConfig config_;
    const BusinessScope scope_;
    JournalWorkerConfig worker_config_;
    JournalIdentity identity_;
    std::unique_ptr<JournalWorker> worker_;
    std::chrono::milliseconds durable_wait_timeout_;
    std::chrono::milliseconds ack_wait_timeout_;
    std::chrono::milliseconds decision_wait_timeout_;
    bool require_state_digest_per_step_;
#ifdef P03_TESTING
    CoordinatorCheckpointHook checkpoint_hook_;
#endif

    std::uint64_t next_event_seq_;
    std::uint64_t last_acknowledged_event_seq_;
    std::uint64_t last_completed_event_seq_;
    std::uint64_t last_state_digest_event_seq_;
    JournalBatchNumber next_batch_{1};
    JournalSequence produced_sequence_{0};
    std::optional<JournalBatchBoundary> last_input_boundary_;
    std::optional<JournalBatchBoundary> last_decision_boundary_;
    std::optional<JournalBatchBoundary> last_state_digest_boundary_;
    const std::uint32_t initial_canonical_crc32_;

    CoordinatorState state_;
    CoordinatorError last_error_;
    mutable std::mutex mutex_;
    std::string diagnostics_;

    std::string format_diagnostics(const char* stage, CoordinatorError err,
                                   const char* detail = "") const {
        std::ostringstream oss;
        oss << "stage=" << stage << " error=" << static_cast<int>(err);
        if (detail && *detail) oss << " detail=" << detail;
        return oss.str();
    }

#ifdef P03_TESTING
    void checkpoint(const char* stage, std::uint64_t event_seq,
                    bool input_durable, bool input_acknowledged,
                    bool step_applied, bool decision_durable,
                    bool state_digest_durable,
                    std::uint64_t core_sequence = 0,
                    std::uint64_t ingress_sequence = 0) {
        if (!checkpoint_hook_) return;
        CoordinatorCheckpointFacts facts;
        facts.stage = stage;
        facts.event_seq = event_seq;
        facts.input_durable = input_durable;
        facts.input_acknowledged = input_acknowledged;
        facts.step_applied = step_applied;
        facts.decision_durable = decision_durable;
        facts.state_digest_durable = state_digest_durable;
        facts.core_sequence = core_sequence;
        facts.ingress_sequence = ingress_sequence;
        facts.canonical_state = core_.canonical_state();
        checkpoint_hook_(facts);
    }
#endif

    CoordinatorError fault(CoordinatorError error, const char* stage, const std::string& detail = {}) {
        last_error_ = error;
        state_ = CoordinatorState::Faulted;
        diagnostics_ = format_diagnostics(stage, error, detail.c_str());
        return error;
    }

    CoordinatorError fault_from_worker(const char* stage) {
        const auto snap = worker_->snapshot();
        if (snap.state == JournalWorkerState::Faulted) {
            return fault(CoordinatorError::WaitDurableWorkerFaulted, stage, "worker faulted");
        }
        if (snap.state == JournalWorkerState::Stopped) {
            return fault(CoordinatorError::WaitDurableWorkerStopped, stage, "worker stopped");
        }
        return fault(CoordinatorError::InternalError, stage, "unexpected worker state");
    }

    CoordinatorError map_admission_error(JournalAdmissionError error, bool decision) {
        switch (error) {
            case JournalAdmissionError::QueueFull:
                return decision ? CoordinatorError::DecisionAdmissionQueueFull
                                : CoordinatorError::AdmissionQueueFull;
            case JournalAdmissionError::CapacityExceeded:
                return decision ? CoordinatorError::DecisionAdmissionCapacityExceeded
                                : CoordinatorError::AdmissionCapacityExceeded;
            case JournalAdmissionError::Poisoned:
                return decision ? CoordinatorError::DecisionAdmissionPoisoned
                                : CoordinatorError::AdmissionPoisoned;
            case JournalAdmissionError::Stopped:
                return decision ? CoordinatorError::DecisionAdmissionStopped
                                : CoordinatorError::AdmissionStopped;
            case JournalAdmissionError::CounterExhausted:
            case JournalAdmissionError::InvalidBatch:
            case JournalAdmissionError::WrongWriter:
            case JournalAdmissionError::SequenceMismatch:
            case JournalAdmissionError::AllocationFailure:
            case JournalAdmissionError::InternalFailure:
            case JournalAdmissionError::None:
                return decision ? CoordinatorError::DecisionAdmissionRejected
                                : CoordinatorError::AdmissionRejected;
        }
        return decision ? CoordinatorError::DecisionAdmissionRejected : CoordinatorError::AdmissionRejected;
    }

    CoordinatorError admit_record(JournalRecordType type, std::vector<std::byte> payload,
                                  JournalBatchBoundary* boundary, bool decision) {
        if (produced_sequence_.value == std::numeric_limits<std::uint64_t>::max()) {
            return fault(CoordinatorError::InternalError, "admit", "journal sequence exhausted");
        }
        JournalBatch batch;
        batch.writer = identity_;
        batch.batch = next_batch_;
        batch.previous_last = produced_sequence_;
        batch.records.push_back(JournalRecord{
            type, business_schema_version,
            JournalSequence{produced_sequence_.value + 1}, std::move(payload)});

        const auto admitted = worker_->admit(std::move(batch));
        if (!admitted.accepted) {
            const auto mapped = map_admission_error(admitted.error, decision);
            return fault(mapped, decision ? "admit_decision" : "admit_input",
                         std::to_string(static_cast<int>(admitted.error)));
        }
        if (admitted.boundary.batch.value != std::numeric_limits<std::uint64_t>::max()) {
            next_batch_ = JournalBatchNumber{admitted.boundary.batch.value + 1};
        } else {
            next_batch_ = JournalBatchNumber{0};
        }
        produced_sequence_ = admitted.boundary.last;
        if (boundary) *boundary = admitted.boundary;
        return CoordinatorError::None;
    }

    CoordinatorError wait_durable(const JournalBatchBoundary& boundary,
                                  std::chrono::milliseconds timeout, const char* stage) {
        const auto deadline = std::chrono::steady_clock::now() + timeout;
        const auto spin_deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(2);
        for (;;) {
            const auto snap = worker_->snapshot();
            if (snap.state != JournalWorkerState::Running) {
                last_error_ = (snap.state == JournalWorkerState::Faulted)
                    ? CoordinatorError::WaitDurableWorkerFaulted
                    : CoordinatorError::WaitDurableWorkerStopped;
                state_ = CoordinatorState::Faulted;
                diagnostics_ = format_diagnostics(stage, last_error_,
                    snap.state == JournalWorkerState::Faulted ? "worker faulted" : "worker stopped");
                return last_error_;
            }
            if (snap.last_durable && covers(*snap.last_durable, boundary)) {
                return CoordinatorError::None;
            }
            if (std::chrono::steady_clock::now() >= deadline) {
                return fault(CoordinatorError::WaitDurableTimeout, stage, "durable timeout");
            }
            wait_pause(deadline, spin_deadline);
        }
    }

    CoordinatorError acknowledge(const JournalBatchBoundary& boundary, const char* stage) {
        const auto deadline = std::chrono::steady_clock::now() + ack_wait_timeout_;
        const auto spin_deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(2);
        for (;;) {
            const auto result = worker_->acknowledge(JournalDurabilityAcknowledgement{
                identity_, boundary.batch, boundary.last});
            switch (result.status) {
                case JournalAckStatus::Accepted:
                    if (result.acknowledged_sequence >= boundary.last.value) {
                        return CoordinatorError::None;
                    }
                    return fault(CoordinatorError::AcknowledgeFailed, stage,
                                 "ack did not advance prefix");
                case JournalAckStatus::Duplicate:
                    return CoordinatorError::None;
                case JournalAckStatus::Stale:
                    if (result.acknowledged_sequence >= boundary.last.value) {
                        return CoordinatorError::None;
                    }
                    return fault(CoordinatorError::AcknowledgeStale, stage, "stale acknowledgement");
                case JournalAckStatus::WrongIdentity:
                    return fault(CoordinatorError::AcknowledgeWrongIdentity, stage, "wrong identity");
                case JournalAckStatus::WrongEpoch:
                    return fault(CoordinatorError::AcknowledgeWrongEpoch, stage, "wrong epoch");
                case JournalAckStatus::InvalidBoundary:
                    return fault(CoordinatorError::AcknowledgeInvalidBoundary, stage, "invalid boundary");
                case JournalAckStatus::NotDurable:
                case JournalAckStatus::FutureBoundary:
                    if (result.state != JournalWorkerState::Running) {
                        return fault(CoordinatorError::AcknowledgeFailed, stage,
                                     "worker not running during acknowledge");
                    }
                    if (std::chrono::steady_clock::now() >= deadline) {
                        return fault(result.status == JournalAckStatus::NotDurable
                                         ? CoordinatorError::AcknowledgeNotDurable
                                         : CoordinatorError::AcknowledgeFutureBoundary,
                                     stage, "acknowledgement timeout");
                    }
                    wait_pause(deadline, spin_deadline);
                    continue;
            }
            return fault(CoordinatorError::AcknowledgeFailed, stage,
                         std::to_string(static_cast<int>(result.status)));
        }
    }

    CoordinatorError publish_marker() {
        const auto config_encoded = encode_business_config(config_);
        if (config_encoded.error != BusinessCodecError::None) {
            return fault(CoordinatorError::InternalError, "encode_marker_config",
                         std::to_string(static_cast<int>(config_encoded.error)));
        }
        BusinessRecoveryMarker marker{
            1,
            config_,
            1,
            initial_canonical_crc32_,
            business_config_crc32(config_),
            0,
            0,
            0};
        const auto encoded = encode_business_recovery_marker(marker);
        if (encoded.error != BusinessCodecError::None) {
            return fault(CoordinatorError::InternalError, "encode_marker",
                         std::to_string(static_cast<int>(encoded.error)));
        }
        JournalBatchBoundary boundary;
        const auto admitted = admit_record(JournalRecordType::RecoveryMarker,
                                           encoded.bytes, &boundary, false);
        if (admitted != CoordinatorError::None) return admitted;
        if (wait_durable(boundary, durable_wait_timeout_, "marker_durable") != CoordinatorError::None) {
            return last_error_;
        }
        if (acknowledge(boundary, "marker_ack") != CoordinatorError::None) {
            return last_error_;
        }
#ifdef P03_TESTING
        checkpoint("marker_durable_acked", 0, false, false, false, false, false);
#endif
        return CoordinatorError::None;
    }

    StepExecutionResult make_result(CoordinatorError err, CoordinatorState st,
                                    std::uint64_t event_seq, std::uint64_t input_batch,
                                    std::uint64_t input_last_sequence,
                                    const StepResult& step_result = {},
                                    const std::optional<BusinessDecision>& decision = {},
                                    const std::optional<BusinessStateDigest>& state_digest = {},
                                    bool decision_durable = false,
                                    bool state_digest_durable = false,
                                    bool input_durable = false,
                                    bool input_acknowledged = false,
                                    bool step_applied = false) {
        StepExecutionResult result;
        result.error = err;
        result.state = st;
        result.event_seq = event_seq;
        result.input_batch = input_batch;
        result.input_last_sequence = input_last_sequence;
        result.step_result = step_result;
        result.decision = decision;
        result.state_digest = state_digest;
        result.input_durable = input_durable;
        result.input_acknowledged = input_acknowledged;
        result.step_applied = step_applied;
        result.decision_durable = decision_durable;
        result.state_digest_durable = state_digest_durable;
        result.diagnostics = diagnostics_;
        return result;
    }
};

JournalCoordinator::JournalCoordinator(const CoreConfig& config,
                                       CoordinatorConfig coordinator_config)
    : impl_(std::make_unique<Impl>(config, coordinator_config)) {}

JournalCoordinator::~JournalCoordinator() noexcept = default;

CoordinatorError JournalCoordinator::initialize(std::filesystem::path journal_path) {
    std::lock_guard lock(impl_->mutex_);
    if (impl_->state_ != CoordinatorState::Uninitialized) {
        impl_->last_error_ = CoordinatorError::AlreadyProcessing;
        return impl_->last_error_;
    }
    if (!impl_->config_.contract.synthetic_fixture) {
        return impl_->fault(CoordinatorError::InvalidConfig, "initialize", "not synthetic fixture");
    }
    auto created = JournalWorker::create_new(std::move(journal_path), impl_->worker_config_);
    if (created.error != JournalWorkerCreateError::None || !created.worker) {
        return impl_->fault(CoordinatorError::InternalError, "initialize",
                            "worker create error=" + std::to_string(static_cast<int>(created.error)) +
                            " file_error=" + std::to_string(static_cast<int>(created.file_error)) +
                            " os_error=" + std::to_string(created.os_error));
    }
    impl_->worker_ = std::move(created.worker);

    const auto marker_error = impl_->publish_marker();
    if (marker_error != CoordinatorError::None) {
        return marker_error;
    }

    impl_->state_ = CoordinatorState::Ready;
    impl_->last_error_ = CoordinatorError::None;
    impl_->diagnostics_ = "initialized";
    return CoordinatorError::None;
}

StepExecutionResult JournalCoordinator::submit(const BusinessEvent& event, LogicalTime logical_time) {
    std::lock_guard lock(impl_->mutex_);
    if (impl_->state_ == CoordinatorState::Faulted) {
        return impl_->make_result(impl_->last_error_, impl_->state_, 0, 0, 0);
    }
    if (impl_->state_ == CoordinatorState::Stopped) {
        // A cleanly stopped Coordinator executes nothing. Never report success
        // (last_error_ is None after a clean shutdown) and never restart the Worker.
        return impl_->make_result(CoordinatorError::Stopped, impl_->state_, 0, 0, 0);
    }
    if (impl_->state_ != CoordinatorState::Ready) {
        return impl_->make_result(CoordinatorError::NotInitialized, impl_->state_, 0, 0, 0);
    }
    if (!impl_->worker_) {
        return impl_->make_result(
            impl_->fault(CoordinatorError::NotInitialized, "submit", "no worker"),
            impl_->state_, 0, 0, 0);
    }
    const auto pre_snap = impl_->worker_->snapshot();
    if (pre_snap.state != JournalWorkerState::Running) {
        return impl_->make_result(impl_->fault_from_worker("submit_precheck"), impl_->state_, 0, 0, 0);
    }

    // Stage facts for this attempt. Once a stage succeeds it stays true in the
    // returned result, even if a later stage fails.
    bool input_durable = false;
    bool input_acknowledged = false;
    bool step_applied = false;

    const std::uint64_t event_seq = impl_->next_event_seq_;
    if (event_seq == std::numeric_limits<std::uint64_t>::max()) {
        return impl_->make_result(
            impl_->fault(CoordinatorError::InternalError, "submit", "event sequence exhausted"),
            impl_->state_, 0, 0, 0);
    }
    BusinessInput input;
    input.event = event;
    input.logical_time = logical_time;
    input.event_seq = event_seq;

    const auto encoded = encode_business_input(input);
    if (encoded.error != BusinessCodecError::None) {
        return impl_->make_result(
            impl_->fault(CoordinatorError::EncodeInputFailed, "encode_input",
                         std::to_string(static_cast<int>(encoded.error))),
            impl_->state_, event_seq, 0, 0);
    }

    impl_->state_ = CoordinatorState::InputAdmitted;
    JournalBatchBoundary input_boundary;
    const auto admit_error = impl_->admit_record(JournalRecordType::TxInput, encoded.bytes,
                                                 &input_boundary, false);
    if (admit_error != CoordinatorError::None) {
        return impl_->make_result(admit_error, impl_->state_, event_seq, 0, 0);
    }

    impl_->state_ = CoordinatorState::InputDurablePublished;
    if (impl_->wait_durable(input_boundary, impl_->durable_wait_timeout_, "input_durable") !=
        CoordinatorError::None) {
        return impl_->make_result(impl_->last_error_, impl_->state_,
                                  event_seq, input_boundary.batch.value, input_boundary.last.value);
    }
    input_durable = true;
#ifdef P03_TESTING
    impl_->checkpoint("input_durable_before_ack", event_seq, true, false, false, false, false);
#endif

    impl_->state_ = CoordinatorState::InputAcknowledged;
    if (impl_->acknowledge(input_boundary, "input_ack") != CoordinatorError::None) {
        return impl_->make_result(impl_->last_error_, impl_->state_,
                                  event_seq, input_boundary.batch.value, input_boundary.last.value,
                                  {}, {}, {}, false, false, input_durable);
    }
    // The Worker accepted the exact durable input boundary; keep that fact even if
    // the post-ACK liveness re-check prevents the step.
    input_acknowledged = true;
    const auto ack_snap = impl_->worker_->snapshot();
    if (ack_snap.state != JournalWorkerState::Running) {
        return impl_->make_result(impl_->fault_from_worker("post_ack_precheck"), impl_->state_,
                                  event_seq, input_boundary.batch.value, input_boundary.last.value,
                                  {}, {}, {}, false, false, input_durable, input_acknowledged);
    }
    if (!ack_snap.last_acknowledged ||
        ack_snap.last_acknowledged->last.value < input_boundary.last.value) {
        return impl_->make_result(
            impl_->fault(CoordinatorError::AcknowledgeFailed, "post_ack_precheck",
                         "acknowledged prefix does not cover input"),
            impl_->state_, event_seq, input_boundary.batch.value, input_boundary.last.value,
            {}, {}, {}, false, false, input_durable, input_acknowledged);
    }
    impl_->last_acknowledged_event_seq_ = event_seq;
    impl_->last_input_boundary_ = input_boundary;
#ifdef P03_TESTING
    impl_->checkpoint("input_acked_before_step", event_seq, true, true, false, false, false);
#endif

    impl_->state_ = CoordinatorState::StepApplied;
    StepResult step_result;
    try {
        step_result = impl_->core_.step(event, logical_time);
    } catch (const std::exception&) {
        return impl_->make_result(
            impl_->fault(CoordinatorError::StepError, "step", "step threw"),
            impl_->state_, event_seq, input_boundary.batch.value, input_boundary.last.value,
            {}, {}, {}, false, false, input_durable, input_acknowledged);
    } catch (...) {
        return impl_->make_result(
            impl_->fault(CoordinatorError::StepError, "step", "step threw"),
            impl_->state_, event_seq, input_boundary.batch.value, input_boundary.last.value,
            {}, {}, {}, false, false, input_durable, input_acknowledged);
    }
    step_applied = true;
    impl_->last_completed_event_seq_ = event_seq;
    impl_->next_event_seq_ = event_seq + 1;
#ifdef P03_TESTING
    impl_->checkpoint("step_applied_before_decision", event_seq, true, true, true, false, false,
                      step_result.core_sequence, step_result.ingress_sequence);
#endif

    BusinessDecision decision;
    decision.event_seq = event_seq;
    decision.input_batch = input_boundary.batch.value;
    decision.input_last_sequence = input_boundary.last.value;
    decision.result = step_result;

    impl_->state_ = CoordinatorState::DecisionPending;
    const auto decision_encoded = encode_business_decision(decision);
    if (decision_encoded.error != BusinessCodecError::None) {
        return impl_->make_result(
            impl_->fault(CoordinatorError::EncodeDecisionFailed, "encode_decision",
                         std::to_string(static_cast<int>(decision_encoded.error))),
            impl_->state_, event_seq, input_boundary.batch.value, input_boundary.last.value,
            step_result, decision, {}, false, false,
            input_durable, input_acknowledged, step_applied);
    }
    JournalBatchBoundary decision_boundary;
    const auto decision_admit = impl_->admit_record(JournalRecordType::TxDecision,
                                                    decision_encoded.bytes,
                                                    &decision_boundary, true);
    if (decision_admit != CoordinatorError::None) {
        return impl_->make_result(decision_admit, impl_->state_, event_seq,
                                  input_boundary.batch.value, input_boundary.last.value,
                                  step_result, decision, {}, false, false,
                                  input_durable, input_acknowledged, step_applied);
    }
    if (impl_->wait_durable(decision_boundary, impl_->decision_wait_timeout_,
                            "decision_durable") != CoordinatorError::None) {
        return impl_->make_result(impl_->last_error_, impl_->state_, event_seq,
                                  input_boundary.batch.value, input_boundary.last.value,
                                  step_result, decision, {}, false, false,
                                  input_durable, input_acknowledged, step_applied);
    }
    if (impl_->acknowledge(decision_boundary, "decision_ack") != CoordinatorError::None) {
        return impl_->make_result(impl_->last_error_, impl_->state_, event_seq,
                                  input_boundary.batch.value, input_boundary.last.value,
                                  step_result, decision, {}, false, false,
                                  input_durable, input_acknowledged, step_applied);
    }
    impl_->last_decision_boundary_ = decision_boundary;
    impl_->state_ = CoordinatorState::DecisionDurable;
#ifdef P03_TESTING
    impl_->checkpoint("decision_durable_acked", event_seq, true, true, true, true, false,
                      step_result.core_sequence, step_result.ingress_sequence);
#endif

    std::optional<BusinessStateDigest> state_digest;
    bool state_digest_durable = false;
    if (impl_->require_state_digest_per_step_) {
        try {
            const std::string canonical = impl_->core_.canonical_state();
            BusinessStateDigest digest;
            digest.through_event_seq = event_seq;
            digest.core_sequence = step_result.core_sequence;
            digest.canonical_size = canonical.size();
            digest.canonical_crc32 = canonical_crc32(canonical);
            digest.config_digest = business_config_crc32(impl_->config_);
            digest.trading_day = impl_->scope_.day;
            digest.anchor_epoch = impl_->scope_.position_epoch;
            state_digest = digest;
        } catch (...) {
            return impl_->make_result(
                impl_->fault(CoordinatorError::StateDigestEncodeFailed, "build_state_digest",
                             "canonical state failed"),
                impl_->state_, event_seq, input_boundary.batch.value,
                input_boundary.last.value, step_result, decision, {}, true, false,
                input_durable, input_acknowledged, step_applied);
        }
        const auto digest_encoded = encode_business_state_digest(*state_digest);
        if (digest_encoded.error != BusinessCodecError::None) {
            return impl_->make_result(
                impl_->fault(CoordinatorError::StateDigestEncodeFailed, "encode_state_digest",
                             std::to_string(static_cast<int>(digest_encoded.error))),
                impl_->state_, event_seq, input_boundary.batch.value,
                input_boundary.last.value, step_result, decision, state_digest,
                true, false, input_durable, input_acknowledged, step_applied);
        }
        JournalBatchBoundary digest_boundary;
        const auto digest_admit = impl_->admit_record(JournalRecordType::StateDigest,
                                                      digest_encoded.bytes,
                                                      &digest_boundary, true);
        if (digest_admit == CoordinatorError::None &&
            impl_->wait_durable(digest_boundary, impl_->decision_wait_timeout_,
                                "state_digest_durable") == CoordinatorError::None &&
            impl_->acknowledge(digest_boundary, "state_digest_ack") == CoordinatorError::None) {
            impl_->last_state_digest_boundary_ = digest_boundary;
            impl_->last_state_digest_event_seq_ = event_seq;
            state_digest_durable = true;
#ifdef P03_TESTING
            impl_->checkpoint("digest_durable_acked", event_seq, true, true, true, true, true,
                              step_result.core_sequence, step_result.ingress_sequence);
#endif
        } else {
            if (digest_admit == CoordinatorError::None) {
                return impl_->make_result(
                    impl_->last_error_, impl_->state_, event_seq,
                    input_boundary.batch.value, input_boundary.last.value,
                    step_result, decision, state_digest,
                    true, false, input_durable, input_acknowledged, step_applied);
            }
            return impl_->make_result(
                impl_->fault(CoordinatorError::StateDigestAdmissionRejected,
                             "admit_state_digest", "digest admission rejected"),
                impl_->state_, event_seq, input_boundary.batch.value,
                input_boundary.last.value, step_result, decision, state_digest,
                true, false, input_durable, input_acknowledged, step_applied);
        }
    }

    impl_->state_ = CoordinatorState::Ready;
    impl_->last_error_ = CoordinatorError::None;
    impl_->diagnostics_ = "submit ok";
#ifdef P03_TESTING
    impl_->checkpoint("submit_complete", event_seq, true, true, true, true, state_digest_durable,
                      step_result.core_sequence, step_result.ingress_sequence);
#endif
    return impl_->make_result(CoordinatorError::None, CoordinatorState::Ready,
                              event_seq, input_boundary.batch.value, input_boundary.last.value,
                              step_result, decision, state_digest,
                              true, state_digest_durable,
                              input_durable, input_acknowledged, step_applied);
}

CoordinatorSnapshot JournalCoordinator::snapshot() const {
    std::lock_guard lock(impl_->mutex_);
    CoordinatorSnapshot snap;
    snap.state = impl_->state_;
    snap.last_error = impl_->last_error_;
    snap.next_event_seq = impl_->next_event_seq_;
    snap.last_acknowledged_event_seq = impl_->last_acknowledged_event_seq_;
    snap.last_completed_event_seq = impl_->last_completed_event_seq_;
    snap.last_input_boundary = impl_->last_input_boundary_;
    snap.last_decision_boundary = impl_->last_decision_boundary_;
    snap.last_state_digest_boundary = impl_->last_state_digest_boundary_;
    if (impl_->worker_) {
        snap.worker_snapshot = impl_->worker_->snapshot();
    }
    snap.diagnostics = impl_->diagnostics_;
    return snap;
}

bool JournalCoordinator::wait_for_decision_durable(
    std::uint64_t event_seq, std::chrono::steady_clock::time_point deadline) {
    (void)deadline; // The owner thread performs the durable wait synchronously in submit().
    std::lock_guard lock(impl_->mutex_);
    return impl_->last_decision_boundary_.has_value() &&
        impl_->last_completed_event_seq_ >= event_seq;
}

bool JournalCoordinator::wait_for_state_digest_durable(
    std::uint64_t through_event_seq, std::chrono::steady_clock::time_point deadline) {
    (void)deadline; // The owner thread performs the durable wait synchronously in submit().
    std::lock_guard lock(impl_->mutex_);
    return impl_->last_state_digest_boundary_.has_value() &&
        impl_->last_state_digest_event_seq_ >= through_event_seq;
}

JournalWorkerStopResult JournalCoordinator::shutdown() {
    std::lock_guard lock(impl_->mutex_);
    if (impl_->worker_) {
        const auto result = impl_->worker_->stop();
        impl_->state_ = CoordinatorState::Stopped;
        return result;
    }
    JournalWorkerStopResult result;
    result.ok = true;
    result.joined = true;
    result.closed = true;
    impl_->state_ = CoordinatorState::Stopped;
    return result;
}

} // namespace p03
