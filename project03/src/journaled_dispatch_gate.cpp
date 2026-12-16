#include "p03/journaled_dispatch_gate.hpp"
#include <algorithm>
#include <stdexcept>
#include <utility>

namespace p03 {
namespace {

bool text_ok(const std::string& value) noexcept {
    return !value.empty() && value.size() <= 128;
}

bool fence_shape_ok(const r3::CertificateEvidenceFence& fence) noexcept {
    return fence.journal.valid() && fence.run.valid() && !fence.account.account.empty() &&
        fence.day.valid() && !fence.contracts.empty() && fence.recovery_epoch.value != 0 &&
        fence.source_session.valid() && !fence.profile_version.empty();
}

bool fence_equal_impl(const r3::CertificateEvidenceFence& left,
                      const r3::CertificateEvidenceFence& right) noexcept {
    return left.journal == right.journal && left.run == right.run &&
        left.account == right.account && left.day == right.day &&
        left.contracts == right.contracts &&
        left.recovery_epoch == right.recovery_epoch &&
        left.loss_generation == right.loss_generation &&
        left.latch_version == right.latch_version &&
        left.last_event_seq == right.last_event_seq &&
        left.last_core_sequence == right.last_core_sequence &&
        left.last_ingress_sequence == right.last_ingress_sequence &&
        left.coverage_version == right.coverage_version &&
        left.observation_version == right.observation_version &&
        left.profile_version == right.profile_version &&
        left.source_session == right.source_session &&
        left.valid_until == right.valid_until;
}

} // namespace

std::string_view dispatch_endpoint_kind_name(DispatchEndpointKind kind) noexcept {
    switch (kind) {
    case DispatchEndpointKind::LocalSimulation: return "LocalSimulation";
    case DispatchEndpointKind::CtpProduction: return "CtpProduction";
    }
    return "InvalidEndpoint";
}

std::string_view journaled_gate_reason_name(JournaledGateReason reason) noexcept {
    switch (reason) {
    case JournaledGateReason::None: return "None";
    case JournaledGateReason::ProductionCertificateUnavailable:
        return "ProductionCertificateUnavailable";
    case JournaledGateReason::SimulationAuthorizationRequired:
        return "SimulationAuthorizationRequired";
    case JournaledGateReason::WrongEnvironment: return "WrongEnvironment";
    case JournaledGateReason::WrongIdentity: return "WrongIdentity";
    case JournaledGateReason::JournalNotAcknowledged: return "JournalNotAcknowledged";
    case JournaledGateReason::JournalFaulted: return "JournalFaulted";
    case JournaledGateReason::WorkerNotRunning: return "WorkerNotRunning";
    case JournaledGateReason::DecisionNotDurable: return "DecisionNotDurable";
    case JournaledGateReason::KillActive: return "KillActive";
    case JournaledGateReason::LatchMismatch: return "LatchMismatch";
    case JournaledGateReason::LossMismatch: return "LossMismatch";
    case JournaledGateReason::RecoveryMismatch: return "RecoveryMismatch";
    case JournaledGateReason::EvidenceFenceMissing: return "EvidenceFenceMissing";
    case JournaledGateReason::EvidenceFenceMismatch: return "EvidenceFenceMismatch";
    case JournaledGateReason::Expired: return "Expired";
    case JournaledGateReason::Duplicate: return "Duplicate";
    case JournaledGateReason::Capacity: return "Capacity";
    case JournaledGateReason::Closed: return "Closed";
    case JournaledGateReason::Blocked: return "Blocked";
    case JournaledGateReason::InvalidInput: return "InvalidInput";
    case JournaledGateReason::UnknownSend: return "UnknownSend";
    }
    return "InvalidReason";
}

Error SimulationDispatchAuthorization::validate_shape() const noexcept {
    if (schema_version != 1) return Error::InvalidInput;
    const auto shape = authorization.validate_shape();
    if (shape != Error::None) return shape;
    if (!simulation_only || production_trust) return Error::Blocked;
    if (!text_ok(simulation_profile) || !text_ok(simulation_session)) return Error::InvalidInput;
    if (recovery_epoch.value == 0) return Error::InvalidInput;
    if (!fence_shape_ok(evidence_fence)) return Error::InvalidInput;
    if (authorization.required_prefix.writer != evidence_fence.journal ||
        authorization.dispatch_epoch.value == 0) {
        return Error::WrongIdentity;
    }
    return Error::None;
}

JournaledDispatchGate::JournaledDispatchGate(JournaledGateConfig config)
    : config_(std::move(config)), epoch_(config_.dispatch_epoch) {
    if (config_.instance == 0 || !config_.run.valid() || !config_.strategy.valid() ||
        config_.dispatch_epoch.value == 0 || config_.capacity == 0 ||
        config_.capacity > slots_.size() || !config_.journal_identity.valid() ||
        !text_ok(config_.scope.account) || !config_.scope.day.valid() ||
        config_.scope.position_epoch == 0 || !text_ok(config_.scope.contract.exchange) ||
        !text_ok(config_.scope.contract.instrument)) {
        throw std::invalid_argument("invalid journaled dispatch gate config");
    }
    if (config_.endpoint == DispatchEndpointKind::LocalSimulation &&
        (!text_ok(config_.simulation_profile) || !text_ok(config_.simulation_session))) {
        throw std::invalid_argument("simulation profile/session required");
    }
    open_ = config_.endpoint == DispatchEndpointKind::LocalSimulation;
}

JournaledGateDecision JournaledDispatchGate::enqueue_production(
    const DispatchAuthorizationFact&) {
    std::lock_guard lock(mutex_);
    last_reason_ = JournaledGateReason::ProductionCertificateUnavailable;
    return JournaledGateDecision{Error::Blocked,
                                 JournaledGateReason::ProductionCertificateUnavailable,
                                 std::nullopt};
}

JournaledGateDecision JournaledDispatchGate::enqueue_simulation(
    const SimulationDispatchAuthorization& simulation) {
    std::lock_guard lock(mutex_);
    if (config_.endpoint != DispatchEndpointKind::LocalSimulation) {
        last_reason_ = JournaledGateReason::WrongEnvironment;
        return JournaledGateDecision{Error::Blocked, JournaledGateReason::WrongEnvironment,
                                     std::nullopt};
    }
    if (simulation.validate_shape() != Error::None) {
        last_reason_ = JournaledGateReason::InvalidInput;
        return JournaledGateDecision{Error::InvalidInput, JournaledGateReason::InvalidInput,
                                     std::nullopt};
    }
    if (simulation.simulation_profile != config_.simulation_profile ||
        simulation.simulation_session != config_.simulation_session) {
        last_reason_ = JournaledGateReason::WrongEnvironment;
        return JournaledGateDecision{Error::Blocked, JournaledGateReason::WrongEnvironment,
                                     std::nullopt};
    }
    if (kill_active_) {
        last_reason_ = JournaledGateReason::KillActive;
        return {Error::Halted, JournaledGateReason::KillActive, std::nullopt};
    }
    if (journal_faulted_) {
        last_reason_ = JournaledGateReason::JournalFaulted;
        return {Error::Halted, JournaledGateReason::JournalFaulted, std::nullopt};
    }
    if (!open_) {
        last_reason_ = JournaledGateReason::Closed;
        return {Error::Halted, JournaledGateReason::Closed, std::nullopt};
    }
    const auto& auth = simulation.authorization;
    if (auth.authorization.instance != config_.instance || auth.scope != config_.scope ||
        auth.run != config_.run || auth.strategy != config_.strategy ||
        auth.dispatch_epoch != config_.dispatch_epoch ||
        auth.required_prefix.writer != config_.journal_identity) {
        last_reason_ = JournaledGateReason::WrongIdentity;
        return {Error::WrongIdentity, JournaledGateReason::WrongIdentity, std::nullopt};
    }
    for (std::size_t index = 0; index < count_; ++index) {
        const auto& slot = *slots_[index];
        if (slot.authorization.command == auth.command ||
            slot.authorization.authorization == auth.authorization) {
            last_reason_ = JournaledGateReason::Duplicate;
            return {Error::Duplicate, JournaledGateReason::Duplicate, std::nullopt};
        }
    }
    if (count_ == config_.capacity) {
        last_reason_ = JournaledGateReason::Capacity;
        return {Error::Capacity, JournaledGateReason::Capacity, std::nullopt};
    }
    const DispatchPermitId permit{config_.instance, static_cast<std::uint64_t>(count_ + 1)};
    Slot slot;
    slot.id = permit;
    slot.authorization = auth;
    slot.state = DispatchPermitState::Queued;
    slot.simulation = true;
    slot.cancel = simulation.cancel;
    slot.simulation_authorization = simulation;
    slots_[count_].emplace(std::move(slot));
    ++count_;
    last_reason_ = JournaledGateReason::None;
    return {Error::None, JournaledGateReason::None, permit};
}

Error JournaledDispatchGate::update_evidence(
    const JournaledGateJournalEvidence& journal,
    const JournaledGateRecoveryEvidence& recovery) {
    std::lock_guard lock(mutex_);
    if (!journal.identity.valid() || journal.identity != config_.journal_identity ||
        journal.acknowledged_sequence > journal.durable_sequence) {
        journal_faulted_ = true;
        open_ = false;
        last_reason_ = JournaledGateReason::WrongIdentity;
        return Error::WrongIdentity;
    }
    journal_ = journal;
    recovery_ = recovery;
    evidence_present_ = true;
    if (recovery.kill_active) kill_locked();
    if (journal.faulted || journal.worker_state != JournalWorkerState::Running) {
        journal_faulted_ = true;
        open_ = false;
        last_reason_ = JournaledGateReason::JournalFaulted;
        return Error::Halted;
    }
    if (config_.endpoint == DispatchEndpointKind::CtpProduction) {
        // No valid production RecoveryCertificate type exists. A caller boolean
        // cannot open production; production remains closed.
        open_ = false;
        last_reason_ = JournaledGateReason::ProductionCertificateUnavailable;
    } else if (!kill_active_ && !journal_faulted_) {
        open_ = true;
    }
    return Error::None;
}

bool JournaledDispatchGate::fence_valid(const r3::CertificateEvidenceFence& fence) const noexcept {
    return fence_shape_ok(fence);
}

bool JournaledDispatchGate::fence_equal(
    const r3::CertificateEvidenceFence& left,
    const r3::CertificateEvidenceFence& right) const noexcept {
    return fence_equal_impl(left, right);
}

Error JournaledDispatchGate::eligibility_locked(
    const Slot& slot, LogicalTime now, JournaledGateReason& reason) const {
    reason = JournaledGateReason::None;
    if (kill_active_) {
        reason = JournaledGateReason::KillActive;
        return Error::Halted;
    }
    if (journal_faulted_) {
        reason = JournaledGateReason::JournalFaulted;
        return Error::Halted;
    }
    if (!open_) {
        reason = JournaledGateReason::Closed;
        return Error::Halted;
    }
    if (!evidence_present_) {
        reason = JournaledGateReason::JournalNotAcknowledged;
        return Error::Blocked;
    }
    if (journal_.faulted || journal_.worker_state != JournalWorkerState::Running) {
        reason = JournaledGateReason::WorkerNotRunning;
        return Error::Halted;
    }
    const auto& auth = slot.authorization;
    if (!journal_.identity.valid() ||
        journal_.identity != auth.required_prefix.writer ||
        journal_.identity != config_.journal_identity) {
        reason = JournaledGateReason::WrongIdentity;
        return Error::WrongIdentity;
    }
    if (journal_.acknowledged_sequence < auth.required_prefix.required_journal_seq.value ||
        journal_.durable_sequence < auth.required_prefix.required_journal_seq.value) {
        reason = JournaledGateReason::JournalNotAcknowledged;
        return Error::Blocked;
    }
    if (!journal_.last_decision_boundary ||
        journal_.last_decision_boundary->validate_shape() != Error::None ||
        journal_.last_decision_boundary->writer != journal_.identity ||
        journal_.last_decision_boundary->last.value > journal_.durable_sequence) {
        reason = JournaledGateReason::DecisionNotDurable;
        return Error::Blocked;
    }
    if (auth.expires_at != 0 && now > auth.expires_at) {
        reason = JournaledGateReason::Expired;
        return Error::Blocked;
    }
    if (!slot.simulation || !slot.simulation_authorization) {
        reason = JournaledGateReason::ProductionCertificateUnavailable;
        return Error::Blocked;
    }
    const auto& simulation = *slot.simulation_authorization;
    if (config_.endpoint != DispatchEndpointKind::LocalSimulation ||
        simulation.simulation_profile != config_.simulation_profile ||
        simulation.simulation_session != config_.simulation_session) {
        reason = JournaledGateReason::WrongEnvironment;
        return Error::Blocked;
    }
    if (recovery_.recovery_epoch != simulation.recovery_epoch) {
        reason = JournaledGateReason::RecoveryMismatch;
        return Error::Blocked;
    }
    if (recovery_.loss_generation != simulation.loss_generation) {
        reason = JournaledGateReason::LossMismatch;
        return Error::Blocked;
    }
    if (recovery_.latch_version != simulation.latch_version) {
        reason = JournaledGateReason::LatchMismatch;
        return Error::Blocked;
    }
    if (!fence_valid(recovery_.fence) || !fence_valid(simulation.evidence_fence)) {
        reason = JournaledGateReason::EvidenceFenceMissing;
        return Error::Blocked;
    }
    if (!fence_equal(recovery_.fence, simulation.evidence_fence)) {
        reason = JournaledGateReason::EvidenceFenceMismatch;
        return Error::Blocked;
    }
    return Error::None;
}

JournaledDispatchGate::Slot* JournaledDispatchGate::find_locked(DispatchPermitId id) {
    if (id.instance != config_.instance || id.serial == 0 || id.serial > count_) return nullptr;
    return &*slots_[static_cast<std::size_t>(id.serial - 1)];
}

const JournaledDispatchGate::Slot* JournaledDispatchGate::find_locked(DispatchPermitId id) const {
    if (id.instance != config_.instance || id.serial == 0 || id.serial > count_) return nullptr;
    return &*slots_[static_cast<std::size_t>(id.serial - 1)];
}

Error JournaledDispatchGate::claim(DispatchPermitId id, LogicalTime now) {
    std::lock_guard lock(mutex_);
    auto* slot = find_locked(id);
    if (!slot) {
        last_reason_ = JournaledGateReason::WrongIdentity;
        return Error::WrongIdentity;
    }
    if (slot->state != DispatchPermitState::Queued) {
        if (kill_active_ && slot->state == DispatchPermitState::AbortedBeforeCall) {
            last_reason_ = JournaledGateReason::KillActive;
            return Error::Halted;
        }
        last_reason_ = JournaledGateReason::Duplicate;
        return Error::Duplicate;
    }
    JournaledGateReason reason{};
    const auto error = eligibility_locked(*slot, now, reason);
    if (error != Error::None) {
        last_reason_ = reason;
        return error;
    }
    slot->state = DispatchPermitState::Claimed;
    last_reason_ = JournaledGateReason::None;
    return Error::None;
}

Error JournaledDispatchGate::try_commit_call(DispatchPermitId id, LogicalTime now) {
    std::lock_guard lock(mutex_);
    auto* slot = find_locked(id);
    if (!slot) {
        last_reason_ = JournaledGateReason::WrongIdentity;
        return Error::WrongIdentity;
    }
    if (slot->state != DispatchPermitState::Claimed) {
        last_reason_ = JournaledGateReason::Blocked;
        return Error::Blocked;
    }
    JournaledGateReason reason{};
    const auto error = eligibility_locked(*slot, now, reason);
    if (error != Error::None) {
        slot->state = DispatchPermitState::AbortedBeforeCall;
        last_reason_ = reason;
        return error;
    }
    slot->state = DispatchPermitState::CallCommitted;
    last_reason_ = JournaledGateReason::None;
    return Error::None;
}

Error JournaledDispatchGate::call_returned(DispatchPermitId id, Error call_error) {
    std::lock_guard lock(mutex_);
    auto* slot = find_locked(id);
    if (!slot) {
        last_reason_ = JournaledGateReason::WrongIdentity;
        return Error::WrongIdentity;
    }
    if (slot->state != DispatchPermitState::CallCommitted) {
        last_reason_ = JournaledGateReason::Blocked;
        return Error::Blocked;
    }
    slot->state = DispatchPermitState::CallReturned;
    slot->call_error = call_error;
    slot->unknown_after_commit = false;
    last_reason_ = JournaledGateReason::None;
    return Error::None;
}

Error JournaledDispatchGate::mark_call_unknown(DispatchPermitId id) {
    std::lock_guard lock(mutex_);
    auto* slot = find_locked(id);
    if (!slot) {
        last_reason_ = JournaledGateReason::WrongIdentity;
        return Error::WrongIdentity;
    }
    if (slot->state != DispatchPermitState::CallCommitted) {
        last_reason_ = JournaledGateReason::Blocked;
        return Error::Blocked;
    }
    slot->unknown_after_commit = true;
    last_reason_ = JournaledGateReason::UnknownSend;
    return Error::None;
}

Error JournaledDispatchGate::abort_before_call(DispatchPermitId id) {
    std::lock_guard lock(mutex_);
    auto* slot = find_locked(id);
    if (!slot) {
        last_reason_ = JournaledGateReason::WrongIdentity;
        return Error::WrongIdentity;
    }
    if (slot->state != DispatchPermitState::Queued &&
        slot->state != DispatchPermitState::Claimed) {
        last_reason_ = JournaledGateReason::Blocked;
        return Error::Blocked;
    }
    slot->state = DispatchPermitState::AbortedBeforeCall;
    last_reason_ = JournaledGateReason::None;
    return Error::None;
}

void JournaledDispatchGate::kill_locked() {
    kill_active_ = true;
    open_ = false;
    for (std::size_t index = 0; index < count_; ++index) {
        auto& slot = *slots_[index];
        if (slot.state == DispatchPermitState::Queued ||
            slot.state == DispatchPermitState::Claimed) {
            slot.state = DispatchPermitState::AbortedBeforeCall;
        } else if (slot.state == DispatchPermitState::CallCommitted) {
            slot.unknown_after_commit = true;
        }
    }
}

void JournaledDispatchGate::kill() {
    std::lock_guard lock(mutex_);
    kill_locked();
    last_reason_ = JournaledGateReason::KillActive;
}

JournaledGateSnapshot JournaledDispatchGate::snapshot() const {
    std::lock_guard lock(mutex_);
    JournaledGateSnapshot snapshot;
    snapshot.open = open_;
    snapshot.kill_active = kill_active_;
    snapshot.journal_faulted = journal_faulted_;
    snapshot.epoch = epoch_;
    snapshot.recovery_epoch = recovery_.recovery_epoch;
    snapshot.loss_generation = recovery_.loss_generation;
    snapshot.latch_version = recovery_.latch_version;
    snapshot.total = count_;
    for (std::size_t index = 0; index < count_; ++index) {
        const auto& slot = *slots_[index];
        switch (slot.state) {
        case DispatchPermitState::Queued: ++snapshot.queued; break;
        case DispatchPermitState::Claimed: ++snapshot.claimed; break;
        case DispatchPermitState::CallCommitted:
            ++snapshot.committed;
            if (slot.unknown_after_commit) ++snapshot.unknown;
            break;
        case DispatchPermitState::CallReturned: ++snapshot.returned; break;
        case DispatchPermitState::AbortedBeforeCall: ++snapshot.aborted; break;
        }
    }
    return snapshot;
}

std::optional<JournaledGatePermitSnapshot> JournaledDispatchGate::permit(
    DispatchPermitId id) const {
    std::lock_guard lock(mutex_);
    const auto* slot = find_locked(id);
    if (!slot) return std::nullopt;
    return JournaledGatePermitSnapshot{slot->id, slot->authorization, slot->state,
                                       slot->cancel, slot->simulation,
                                       slot->unknown_after_commit, slot->call_error};
}

bool JournaledDispatchGate::kill_active() const {
    std::lock_guard lock(mutex_);
    return kill_active_;
}

JournaledGateReason JournaledDispatchGate::last_reason() const {
    std::lock_guard lock(mutex_);
    return last_reason_;
}

} // namespace p03
