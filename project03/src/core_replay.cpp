#include "p03/core_replay.hpp"
#include "p03/journal_format.hpp"
#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <memory>
#include <new>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

namespace p03 {
namespace {

constexpr std::uint16_t replay_business_schema =
    static_cast<std::uint16_t>(business_journal_schema_version);
constexpr std::size_t replay_read_chunk = 1U * 1024U * 1024U;

#ifdef P03_TESTING
std::atomic<bool> g_replay_fail_allocation{false};
#endif

std::uint32_t canonical_crc32(const std::string& canonical) noexcept {
    return journal_crc32(std::span<const std::byte>(
        reinterpret_cast<const std::byte*>(canonical.data()), canonical.size()));
}

std::string bounded(std::string value, std::size_t limit = 192) {
    if (value.size() > limit) {
        value.resize(limit);
    }
    return value;
}

std::string id_text(const Id<CommandTag>& id) {
    return std::to_string(id.instance) + ":" + std::to_string(id.serial);
}
std::string id_text(const Id<OrderTag>& id) {
    return std::to_string(id.instance) + ":" + std::to_string(id.serial);
}
std::string id_text(const Id<CancelTag>& id) {
    return std::to_string(id.instance) + ":" + std::to_string(id.serial);
}

bool compare_step_result(const StepResult& expected,
                         const StepResult& replayed,
                         std::string& field,
                         std::string& recorded,
                         std::string& replayed_text) {
    const auto mismatch = [&](const char* name, std::string left, std::string right) {
        field = name;
        recorded = std::move(left);
        replayed_text = std::move(right);
        return false;
    };
    if (expected.error != replayed.error) {
        return mismatch("result.error",
                        std::to_string(static_cast<int>(expected.error)),
                        std::to_string(static_cast<int>(replayed.error)));
    }
    if (expected.applied != replayed.applied) {
        return mismatch("result.applied",
                        expected.applied ? "true" : "false",
                        replayed.applied ? "true" : "false");
    }
    if (expected.admission != replayed.admission) {
        return mismatch("result.admission",
                        std::to_string(static_cast<int>(expected.admission)),
                        std::to_string(static_cast<int>(replayed.admission)));
    }
    if (expected.command != replayed.command) {
        return mismatch("result.command", id_text(expected.command), id_text(replayed.command));
    }
    if (expected.core_sequence != replayed.core_sequence) {
        return mismatch("result.core_sequence",
                        std::to_string(expected.core_sequence),
                        std::to_string(replayed.core_sequence));
    }
    if (expected.ingress_sequence != replayed.ingress_sequence) {
        return mismatch("result.ingress_sequence",
                        std::to_string(expected.ingress_sequence),
                        std::to_string(replayed.ingress_sequence));
    }
    if (expected.order.has_value() != replayed.order.has_value()) {
        return mismatch("result.order.present",
                        expected.order.has_value() ? "true" : "false",
                        replayed.order.has_value() ? "true" : "false");
    }
    if (expected.order.has_value() && !(*expected.order == *replayed.order)) {
        return mismatch("result.order", id_text(*expected.order), id_text(*replayed.order));
    }
    if (expected.cancel.has_value() != replayed.cancel.has_value()) {
        return mismatch("result.cancel.present",
                        expected.cancel.has_value() ? "true" : "false",
                        replayed.cancel.has_value() ? "true" : "false");
    }
    if (expected.cancel.has_value() && !(*expected.cancel == *replayed.cancel)) {
        return mismatch("result.cancel", id_text(*expected.cancel), id_text(*replayed.cancel));
    }
    return true;
}

class ReplaySession {
public:
    explicit ReplaySession(const ReplayOptions& options) : options_(options) {}

    ReplayResult run(std::span<const std::byte> bytes) {
        try {
            execute(bytes);
        } catch (const std::bad_alloc&) {
            resource_failure();
        } catch (const std::length_error&) {
            resource_failure();
        } catch (const std::exception&) {
            result_.status = ReplayStatus::Failed;
            result_.failure = ReplayFailure::InternalFailure;
            result_.diagnostic_only = true;
            result_.state_view.reset();
        } catch (...) {
            result_.status = ReplayStatus::Failed;
            result_.failure = ReplayFailure::InternalFailure;
            result_.diagnostic_only = true;
            result_.state_view.reset();
        }
        return std::move(result_);
    }

private:
    struct PendingInput {
        BusinessInput input;
        std::uint64_t batch{};
        std::uint64_t last_sequence{};
    };

    const ReplayOptions& options_;
    ReplayResult result_;
    std::optional<CoreConfig> config_;
    std::unique_ptr<CoreLoop> core_;
    std::uint32_t config_digest_{};
    std::uint64_t expected_event_seq_{1};
    std::uint64_t last_verified_event_seq_{};
    std::uint64_t last_core_sequence_{};
    std::uint64_t last_ingress_sequence_{};
    LogicalTime last_logical_time_{};
    std::uint64_t last_digest_event_seq_{};
    std::optional<PendingInput> pending_;
    bool marker_seen_{};
    bool marker_external_latch_{};
    bool failed_{};

    std::size_t diagnostic_limit() const noexcept {
        return std::min<std::size_t>(options_.max_diagnostics, result_.diagnostics.size());
    }

    void add_diagnostic(ReplayFailure failure,
                        std::uint64_t event_seq,
                        std::uint64_t journal_batch,
                        std::uint64_t journal_record_seq,
                        std::string field,
                        std::string recorded,
                        std::string replayed,
                        std::string detail = {}) {
        ++result_.diagnostic_total;
        if (result_.diagnostic_count >= diagnostic_limit()) {
            return;
        }
        auto& diagnostic = result_.diagnostics[result_.diagnostic_count++];
        diagnostic.failure = failure;
        diagnostic.event_seq = event_seq;
        diagnostic.journal_batch = journal_batch;
        diagnostic.journal_record_seq = journal_record_seq;
        diagnostic.field = bounded(std::move(field));
        diagnostic.recorded = bounded(std::move(recorded));
        diagnostic.replayed = bounded(std::move(replayed));
        diagnostic.detail = bounded(std::move(detail));
    }

    bool fail(ReplayFailure failure,
              std::uint64_t event_seq,
              std::uint64_t journal_batch,
              std::uint64_t journal_record_seq,
              std::string field,
              std::string recorded,
              std::string replayed,
              std::string detail = {}) {
        result_.status = ReplayStatus::Failed;
        result_.failure = failure;
        result_.diagnostic_only = true;
        result_.state_view.reset();
        add_diagnostic(failure, event_seq, journal_batch, journal_record_seq,
                       std::move(field), std::move(recorded), std::move(replayed),
                       std::move(detail));
        failed_ = true;
        return false;
    }

    void resource_failure() {
        result_.status = ReplayStatus::Failed;
        result_.failure = ReplayFailure::ResourceFailure;
        result_.diagnostic_only = true;
        result_.state_view.reset();
        ++result_.diagnostic_total;
        failed_ = true;
    }

    static ReplayFailure map_codec_error(BusinessCodecError error) noexcept {
        switch (error) {
            case BusinessCodecError::None:
                return ReplayFailure::None;
            case BusinessCodecError::UnsupportedSchemaVersion:
                return ReplayFailure::UnsupportedSchema;
            case BusinessCodecError::UnknownRecordType:
                return ReplayFailure::UnsupportedSchema;
            case BusinessCodecError::UnknownEventKind:
                return ReplayFailure::UnknownEventKind;
            case BusinessCodecError::TruncatedPayload:
            case BusinessCodecError::InvalidLength:
            case BusinessCodecError::InvalidEnum:
            case BusinessCodecError::InvalidField:
            case BusinessCodecError::TrailingBytes:
            case BusinessCodecError::ArithmeticOverflow:
                return ReplayFailure::UnsupportedSchema;
            case BusinessCodecError::LimitExceeded:
            case BusinessCodecError::AllocationFailure:
                return ReplayFailure::ResourceFailure;
            case BusinessCodecError::IdentityMismatch:
                return ReplayFailure::MarkerConfig;
        }
        return ReplayFailure::InternalFailure;
    }

    void fill_tail(const JournalScanResult& scan) {
        result_.tail.scan_status = scan.status;
        result_.tail.scan_tail = scan.tail;
        result_.tail.complete_bytes = scan.complete_bytes;
        result_.tail.scanned_bytes = scan.scanned_bytes;
        result_.tail.verified_sequence = scan.verified_sequence;
        result_.tail.first_failure = scan.first_failure;
    }

    bool check_expected_identity(const JournalFileHeader& header) {
        if (!options_.expected_identity) {
            return true;
        }
        if (header.journal != options_.expected_identity->journal) {
            return fail(ReplayFailure::IdentityMismatch, 0, 0, 0, "journal.identity",
                        header.journal.value, options_.expected_identity->journal.value);
        }
        if (header.created_writer_epoch != options_.expected_identity->writer_epoch) {
            return fail(ReplayFailure::EpochMismatch, 0, 0, 0, "journal.writer_epoch",
                        std::to_string(header.created_writer_epoch.value),
                        std::to_string(options_.expected_identity->writer_epoch.value));
        }
        return true;
    }

    bool process_marker(const JournalBatch& batch,
                        const JournalRecord& record,
                        std::size_t batch_index) {
        if (marker_seen_ || batch_index != 0 || batch.batch.value != 1 ||
            record.sequence.value != 1) {
            return fail(ReplayFailure::MarkerLayout, 0, batch.batch.value,
                        record.sequence.value, "marker.position", "batch1/record1", "different");
        }
        const auto decoded = decode_business_recovery_marker(record.payload);
        if (decoded.error != BusinessCodecError::None || !decoded.value) {
            return fail(map_codec_error(decoded.error), 0, batch.batch.value,
                        record.sequence.value, "marker.payload",
                        std::to_string(static_cast<int>(decoded.error)), "decoded");
        }
        const auto& marker = *decoded.value;
        result_.marker.present = true;
        result_.marker.batch = batch.batch.value;
        result_.marker.record_seq = record.sequence.value;
        result_.marker.run_id = marker.run_id;
        result_.marker.initial_event_seq = marker.initial_event_seq;
        result_.marker.initial_canonical_crc32 = marker.initial_canonical_crc32;
        result_.marker.config_digest = marker.config_digest;
        result_.marker.recovery_epoch = marker.recovery_epoch;
        result_.marker.loss_generation = marker.loss_generation;
        result_.marker.latch_version = marker.latch_version;

        // marker.config_digest is not an independent persisted field: the wire
        // format stores the CRC32 of the encoded config bytes and the decoder
        // copies it into config_digest after validating it. Recomputing here is
        // a consistency check over the same bytes, not a second authentication
        // source. StateDigest.config_digest is a separate field checked later.
        const auto recomputed_digest = business_config_crc32(marker.config);
        result_.marker.config_crc_ok = true;
        result_.marker.config_digest_ok = recomputed_digest == marker.config_digest;
        if (!result_.marker.config_digest_ok) {
            return fail(ReplayFailure::MarkerConfig, 0, batch.batch.value,
                        record.sequence.value, "marker.config_digest",
                        std::to_string(marker.config_digest),
                        std::to_string(recomputed_digest));
        }
        if (marker.initial_event_seq != 1) {
            return fail(ReplayFailure::MarkerConfig, 0, batch.batch.value,
                        record.sequence.value, "marker.initial_event_seq",
                        std::to_string(marker.initial_event_seq), "1");
        }
        if (options_.expected_run_id && marker.run_id != *options_.expected_run_id) {
            return fail(ReplayFailure::IdentityMismatch, 0, batch.batch.value,
                        record.sequence.value, "marker.run_id",
                        std::to_string(marker.run_id),
                        std::to_string(*options_.expected_run_id));
        }
        if (marker.config.contract.day != marker.config.anchor.day) {
            return fail(ReplayFailure::MarkerConfig, 0, batch.batch.value,
                        record.sequence.value, "marker.trading_day",
                        std::to_string(marker.config.contract.day.ymd),
                        std::to_string(marker.config.anchor.day.ymd));
        }
        if (options_.expected_config) {
            const auto marker_config = encode_business_config(marker.config);
            const auto expected_config = encode_business_config(*options_.expected_config);
            if (marker_config.error != BusinessCodecError::None ||
                expected_config.error != BusinessCodecError::None) {
                return fail(ReplayFailure::InternalFailure, 0, batch.batch.value,
                            record.sequence.value, "expected_config", "encode_failed", "");
            }
            if (marker_config.bytes != expected_config.bytes) {
                return fail(ReplayFailure::ConfigMismatch, 0, batch.batch.value,
                            record.sequence.value, "marker.config", "marker", "expected");
            }
        }
        try {
            core_ = std::make_unique<CoreLoop>(marker.config);
        } catch (const std::exception&) {
            return fail(ReplayFailure::MarkerConfig, 0, batch.batch.value,
                        record.sequence.value, "marker.config", "invalid", "CoreLoop");
        }
        const auto canonical = core_->canonical_state();
        const auto initial_crc = canonical_crc32(canonical);
        if (initial_crc != marker.initial_canonical_crc32) {
            return fail(ReplayFailure::MarkerConfig, 0, batch.batch.value,
                        record.sequence.value, "marker.initial_canonical_crc32",
                        std::to_string(marker.initial_canonical_crc32),
                        std::to_string(initial_crc));
        }
        result_.marker.initial_crc_ok = true;
        result_.marker.config_constructs_core = true;
        config_.emplace(marker.config);
        config_digest_ = marker.config_digest;
        expected_event_seq_ = marker.initial_event_seq;
        marker_seen_ = true;
        if (marker.recovery_epoch != 0 || marker.loss_generation != 0 ||
            marker.latch_version != 0) {
            marker_external_latch_ = true;
            result_.uncertainty.marker_external_latch_state_present = true;
        }
        return true;
    }

    bool require_digest_before_advancing(std::uint64_t batch_value,
                                         std::uint64_t record_seq,
                                         std::uint64_t event_seq) {
        if (options_.digest_policy != DigestPolicy::RequireForEveryEvent) {
            return true;
        }
        if (last_verified_event_seq_ == 0 ||
            last_digest_event_seq_ == last_verified_event_seq_) {
            return true;
        }
        result_.uncertainty.digest_coverage_gap = true;
        return fail(ReplayFailure::DigestCoverageGap, event_seq, batch_value, record_seq,
                    "digest.coverage",
                    std::to_string(last_verified_event_seq_),
                    std::to_string(last_digest_event_seq_));
    }

    bool process_input(const JournalBatch& batch,
                       const JournalRecord& record,
                       std::uint64_t last_sequence) {
        if (!marker_seen_) {
            return fail(ReplayFailure::MissingMarker, 0, batch.batch.value,
                        record.sequence.value, "marker", "absent", "required");
        }
        if (pending_) {
            return fail(ReplayFailure::DecisionMissing, pending_->input.event_seq,
                        batch.batch.value, record.sequence.value, "decision",
                        "missing", "next_input=" + std::to_string(pending_->input.event_seq));
        }
        if (!require_digest_before_advancing(batch.batch.value, record.sequence.value,
                                             expected_event_seq_)) {
            return false;
        }
        const auto decoded = decode_business_input(record.payload);
        if (decoded.error != BusinessCodecError::None || !decoded.value) {
            return fail(map_codec_error(decoded.error), 0, batch.batch.value,
                        record.sequence.value, "input.payload",
                        std::to_string(static_cast<int>(decoded.error)), "decoded");
        }
        const auto& input = *decoded.value;
        ++result_.coverage.input_records;
        if (result_.coverage.first_event_seq == 0) {
            result_.coverage.first_event_seq = input.event_seq;
        }
        if (input.event_seq < expected_event_seq_) {
            return fail(ReplayFailure::DuplicateEvent, input.event_seq, batch.batch.value,
                        record.sequence.value, "input.event_seq",
                        std::to_string(input.event_seq),
                        std::to_string(expected_event_seq_));
        }
        if (input.event_seq > expected_event_seq_) {
            return fail(ReplayFailure::SequenceGap, input.event_seq, batch.batch.value,
                        record.sequence.value, "input.event_seq",
                        std::to_string(input.event_seq),
                        std::to_string(expected_event_seq_));
        }
        pending_ = PendingInput{input, batch.batch.value, last_sequence};
        return true;
    }

    bool process_decision(const JournalBatch& batch,
                          const JournalRecord& record) {
        if (!marker_seen_) {
            return fail(ReplayFailure::MissingMarker, 0, batch.batch.value,
                        record.sequence.value, "marker", "absent", "required");
        }
        if (!pending_) {
            return fail(ReplayFailure::DecisionAssociation, 0, batch.batch.value,
                        record.sequence.value, "decision.input", "orphan", "no_input");
        }
        const auto decoded = decode_business_decision(record.payload);
        if (decoded.error != BusinessCodecError::None || !decoded.value) {
            return fail(map_codec_error(decoded.error), pending_->input.event_seq,
                        batch.batch.value, record.sequence.value, "decision.payload",
                        std::to_string(static_cast<int>(decoded.error)), "decoded");
        }
        const auto& decision = *decoded.value;
        ++result_.coverage.decision_records;
        if (decision.event_seq != pending_->input.event_seq) {
            return fail(ReplayFailure::DecisionAssociation, pending_->input.event_seq,
                        batch.batch.value, record.sequence.value, "decision.event_seq",
                        std::to_string(decision.event_seq),
                        std::to_string(pending_->input.event_seq));
        }
        if (decision.input_batch != pending_->batch) {
            return fail(ReplayFailure::DecisionAssociation, decision.event_seq,
                        batch.batch.value, record.sequence.value, "decision.input_batch",
                        std::to_string(decision.input_batch),
                        std::to_string(pending_->batch));
        }
        if (decision.input_last_sequence != pending_->last_sequence) {
            return fail(ReplayFailure::DecisionAssociation, decision.event_seq,
                        batch.batch.value, record.sequence.value,
                        "decision.input_last_sequence",
                        std::to_string(decision.input_last_sequence),
                        std::to_string(pending_->last_sequence));
        }
        StepResult replayed;
        try {
            replayed = core_->step(pending_->input.event, pending_->input.logical_time);
        } catch (const std::exception&) {
            return fail(ReplayFailure::StepException, decision.event_seq,
                        batch.batch.value, record.sequence.value, "step", "exception", "");
        }
        ++result_.coverage.applied_steps;
        std::string field;
        std::string recorded;
        std::string replayed_text;
        if (!compare_step_result(decision.result, replayed, field, recorded, replayed_text)) {
            return fail(ReplayFailure::DecisionMismatch, decision.event_seq,
                        batch.batch.value, record.sequence.value, std::move(field),
                        std::move(recorded), std::move(replayed_text));
        }
        last_verified_event_seq_ = decision.event_seq;
        last_core_sequence_ = replayed.core_sequence;
        last_ingress_sequence_ = replayed.ingress_sequence;
        last_logical_time_ = pending_->input.logical_time;
        ++result_.coverage.decision_verified;
        result_.coverage.last_verified_event_seq = last_verified_event_seq_;
        result_.coverage.last_applied_event_seq = last_verified_event_seq_;
        expected_event_seq_ = decision.event_seq + 1;
        pending_.reset();
        return true;
    }

    bool process_digest(const JournalBatch& batch,
                        const JournalRecord& record) {
        if (!marker_seen_) {
            return fail(ReplayFailure::MissingMarker, 0, batch.batch.value,
                        record.sequence.value, "marker", "absent", "required");
        }
        if (pending_) {
            return fail(ReplayFailure::DigestWithoutDecision, pending_->input.event_seq,
                        batch.batch.value, record.sequence.value, "digest.through_event_seq",
                        "digest_present", "decision_missing");
        }
        const auto decoded = decode_business_state_digest(record.payload);
        if (decoded.error != BusinessCodecError::None || !decoded.value) {
            return fail(map_codec_error(decoded.error), 0, batch.batch.value,
                        record.sequence.value, "digest.payload",
                        std::to_string(static_cast<int>(decoded.error)), "decoded");
        }
        const auto& digest = *decoded.value;
        ++result_.coverage.digest_records;
        if (last_verified_event_seq_ == 0) {
            return fail(ReplayFailure::DigestWithoutDecision, digest.through_event_seq,
                        batch.batch.value, record.sequence.value, "digest.through_event_seq",
                        std::to_string(digest.through_event_seq), "0");
        }
        if (digest.through_event_seq == last_digest_event_seq_) {
            return fail(ReplayFailure::DuplicateRecord, digest.through_event_seq,
                        batch.batch.value, record.sequence.value, "digest.through_event_seq",
                        std::to_string(digest.through_event_seq), "duplicate");
        }
        if (digest.through_event_seq != last_verified_event_seq_) {
            return fail(ReplayFailure::DigestCoverageGap, digest.through_event_seq,
                        batch.batch.value, record.sequence.value, "digest.through_event_seq",
                        std::to_string(digest.through_event_seq),
                        std::to_string(last_verified_event_seq_));
        }
        const auto canonical = core_->canonical_state();
        const auto crc = canonical_crc32(canonical);
        const auto mismatch = [&](const char* field,
                                  std::string recorded,
                                  std::string replayed) {
            return fail(ReplayFailure::DigestMismatch, digest.through_event_seq,
                        batch.batch.value, record.sequence.value, field,
                        std::move(recorded), std::move(replayed));
        };
        // Formal definition: StateDigest.core_sequence is the
        // StepResult.core_sequence of the through event, not CoreLoop's
        // cumulative sequence_.
        if (digest.core_sequence != last_core_sequence_) {
            return mismatch("digest.core_sequence",
                            std::to_string(digest.core_sequence),
                            std::to_string(last_core_sequence_));
        }
        if (digest.canonical_size != canonical.size()) {
            return mismatch("digest.canonical_size",
                            std::to_string(digest.canonical_size),
                            std::to_string(canonical.size()));
        }
        if (digest.canonical_crc32 != crc) {
            return mismatch("digest.canonical_crc32",
                            std::to_string(digest.canonical_crc32),
                            std::to_string(crc));
        }
        if (digest.config_digest != config_digest_) {
            return mismatch("digest.config_digest",
                            std::to_string(digest.config_digest),
                            std::to_string(config_digest_));
        }
        if (digest.trading_day != config_->anchor.day) {
            return mismatch("digest.trading_day",
                            std::to_string(digest.trading_day.ymd),
                            std::to_string(config_->anchor.day.ymd));
        }
        if (digest.anchor_epoch != config_->anchor.epoch) {
            return mismatch("digest.anchor_epoch",
                            std::to_string(digest.anchor_epoch),
                            std::to_string(config_->anchor.epoch));
        }
        ++result_.coverage.digest_verified;
        last_digest_event_seq_ = digest.through_event_seq;
        return true;
    }

    bool process_record(const JournalBatch& batch,
                        const JournalRecord& record,
                        std::size_t batch_index,
                        std::uint64_t boundary_last) {
        if (record.schema_version != replay_business_schema) {
            return fail(ReplayFailure::UnsupportedSchema, 0, batch.batch.value,
                        record.sequence.value, "record.schema_version",
                        std::to_string(record.schema_version),
                        std::to_string(replay_business_schema));
        }
        switch (record.type) {
            case JournalRecordType::RecoveryMarker:
                return process_marker(batch, record, batch_index);
            case JournalRecordType::TxInput:
                return process_input(batch, record, boundary_last);
            case JournalRecordType::TxDecision:
                return process_decision(batch, record);
            case JournalRecordType::StateDigest:
                return process_digest(batch, record);
            case JournalRecordType::DispatchIntent:
            case JournalRecordType::ReservationDelta:
                return fail(ReplayFailure::UnsupportedLayout, 0, batch.batch.value,
                            record.sequence.value, "record.type",
                            std::to_string(static_cast<int>(record.type)), "v1_rejects");
        }
        return fail(ReplayFailure::UnknownRecordType, 0, batch.batch.value,
                    record.sequence.value, "record.type",
                    std::to_string(static_cast<int>(record.type)), "unknown");
    }

    bool process_batch(const JournalBatch& batch,
                       const JournalBatchBoundary& boundary,
                       std::size_t batch_index) {
        if (batch.records.size() != 1) {
            const bool contains_marker = std::any_of(
                batch.records.begin(), batch.records.end(), [](const JournalRecord& record) {
                    return record.type == JournalRecordType::RecoveryMarker;
                });
            return fail(contains_marker ? ReplayFailure::MarkerLayout
                                        : ReplayFailure::UnsupportedLayout,
                        0, batch.batch.value,
                        batch.records.empty() ? 0 : batch.records.front().sequence.value,
                        "batch.records", std::to_string(batch.records.size()), "1");
        }
        return process_record(batch, batch.records.front(), batch_index, boundary.last.value);
    }

    void execute(std::span<const std::byte> bytes) {
#ifdef P03_TESTING
        if (g_replay_fail_allocation.exchange(false)) {
            throw std::bad_alloc();
        }
#endif
        const auto scan = journal_scan_bytes(bytes, options_.scan_limits);
        fill_tail(scan);
        if (scan.header_ok) {
            result_.journal_identity = scan.identity;
            result_.writer_epoch = scan.identity.writer_epoch;
        }
        if (scan.status == JournalScanStatus::Empty) {
            result_.status = ReplayStatus::EmptyJournal;
            result_.failure = ReplayFailure::MissingMarker;
            return;
        }
        if (scan.status != JournalScanStatus::Clean &&
            scan.status != JournalScanStatus::TailIncomplete) {
            const auto failure =
                (scan.status == JournalScanStatus::AllocationFailure ||
                 scan.status == JournalScanStatus::FileTooLarge)
                    ? ReplayFailure::ResourceFailure
                    : ReplayFailure::JournalScan;
            result_.status = ReplayStatus::Failed;
            result_.failure = failure;
            result_.diagnostic_only = true;
            add_diagnostic(failure, 0, 0, 0, "scan.status",
                           std::to_string(static_cast<int>(scan.status)),
                           std::to_string(static_cast<int>(JournalScanStatus::Clean)));
            failed_ = true;
            return;
        }
        if (!scan.header_ok) {
            result_.status = ReplayStatus::Failed;
            result_.failure = ReplayFailure::JournalScan;
            result_.diagnostic_only = true;
            failed_ = true;
            return;
        }
        const auto header = decode_journal_file_header(bytes);
        if (header.error != JournalFormatError::None) {
            result_.status = ReplayStatus::Failed;
            result_.failure = ReplayFailure::JournalScan;
            result_.diagnostic_only = true;
            add_diagnostic(ReplayFailure::JournalScan, 0, 0, 0, "header",
                           std::to_string(static_cast<int>(header.error)), "decoded");
            failed_ = true;
            return;
        }
        result_.journal_identity = JournalIdentity{header.header.journal,
                                                   header.header.created_writer_epoch};
        result_.writer_epoch = header.header.created_writer_epoch;
        if (!check_expected_identity(header.header)) {
            return;
        }
        if (bytes.size() < journal_file_header_size) {
            result_.status = ReplayStatus::Failed;
            result_.failure = ReplayFailure::JournalScan;
            result_.diagnostic_only = true;
            failed_ = true;
            return;
        }
        const auto limit = std::min<std::size_t>(scan.complete_bytes, bytes.size());
        std::size_t offset = journal_file_header_size;
        std::size_t batch_index = 0;
        std::optional<JournalBatchBoundary> previous;
        while (offset < limit) {
            const auto remaining = limit - offset;
            const auto decoded = decode_journal_batch(bytes.subspan(offset, remaining),
                                                      header.header);
            if (decoded.error != JournalFormatError::None) {
                result_.status = ReplayStatus::Failed;
                result_.failure = ReplayFailure::JournalScan;
                result_.diagnostic_only = true;
                add_diagnostic(ReplayFailure::JournalScan, 0, 0, 0, "batch.decode",
                               std::to_string(static_cast<int>(decoded.error)),
                               "offset=" + std::to_string(offset));
                failed_ = true;
                return;
            }
            if (decoded.consumed == 0 || decoded.consumed > remaining) {
                result_.status = ReplayStatus::Failed;
                result_.failure = ReplayFailure::JournalScan;
                result_.diagnostic_only = true;
                failed_ = true;
                return;
            }
            if (decoded.batch.writer.journal != header.header.journal) {
                fail(ReplayFailure::IdentityMismatch, 0, decoded.batch.batch.value, 0,
                     "batch.writer.journal", decoded.batch.writer.journal.value,
                     header.header.journal.value);
                return;
            }
            if (decoded.batch.writer.writer_epoch != header.header.created_writer_epoch) {
                fail(ReplayFailure::EpochMismatch, 0, decoded.batch.batch.value, 0,
                     "batch.writer.writer_epoch",
                     std::to_string(decoded.batch.writer.writer_epoch.value),
                     std::to_string(header.header.created_writer_epoch.value));
                return;
            }
            if (previous) {
                if (previous->batch.value == std::numeric_limits<std::uint64_t>::max() ||
                    decoded.boundary.batch.value != previous->batch.value + 1 ||
                    decoded.boundary.previous_last.value != previous->last.value) {
                    fail(ReplayFailure::SequenceGap, 0, decoded.boundary.batch.value,
                         decoded.boundary.first.value, "batch.sequence",
                         std::to_string(decoded.boundary.batch.value),
                         std::to_string(previous->batch.value));
                    return;
                }
            } else if (decoded.boundary.batch.value != 1 ||
                       decoded.boundary.previous_last.value != 0) {
                fail(ReplayFailure::SequenceGap, 0, decoded.boundary.batch.value,
                     decoded.boundary.first.value, "batch.first",
                     std::to_string(decoded.boundary.batch.value), "1");
                return;
            }
            if (!process_batch(decoded.batch, decoded.boundary, batch_index)) {
                return;
            }
            previous = decoded.boundary;
            offset += decoded.consumed;
            ++batch_index;
        }
        if (!marker_seen_) {
            result_.status = ReplayStatus::Failed;
            result_.failure = ReplayFailure::MissingMarker;
            result_.diagnostic_only = true;
            failed_ = true;
            return;
        }
        finalize(scan.status == JournalScanStatus::TailIncomplete);
    }

    void finalize(bool tail_incomplete) {
        result_.tail.tail_may_contain_decision = tail_incomplete;
        result_.uncertainty.tail_incomplete = tail_incomplete;
        result_.uncertainty.external_truth_unverified = true;
        result_.uncertainty.durable_ack_not_reconstructible = true;
        result_.uncertainty.needs_external_reconciliation = true;
        if (!require_digest_before_advancing(0, 0, expected_event_seq_)) {
            return;
        }
        const bool input_only = pending_.has_value();
        if (input_only) {
            result_.uncertainty.input_only_tail = true;
            result_.uncertainty.decision_missing = true;
            result_.uncertainty.input_may_be_unstepped_or_stepped = true;
            result_.coverage.unverified_event_range =
                std::make_pair(pending_->input.event_seq, pending_->input.event_seq);
            if (options_.mode == ReplayMode::InternalStateReconstruction) {
                StepResult replayed;
                try {
                    replayed = core_->step(pending_->input.event,
                                           pending_->input.logical_time);
                } catch (const std::exception&) {
                    fail(ReplayFailure::StepException, pending_->input.event_seq,
                         pending_->batch, pending_->last_sequence, "step", "exception", "");
                    return;
                }
                ++result_.coverage.applied_steps;
                result_.coverage.last_applied_event_seq = pending_->input.event_seq;
                last_core_sequence_ = replayed.core_sequence;
                last_ingress_sequence_ = replayed.ingress_sequence;
                last_logical_time_ = pending_->input.logical_time;
                result_.uncertainty.input_only_applied = true;
            }
        }
        // decisions_complete means every Input discovered in the verified prefix
        // has a verified Decision. It is vacuously true when no Input exists
        // (MarkerOnly); it does not claim journal or external completeness.
        result_.coverage.decisions_complete =
            result_.coverage.decision_verified == result_.coverage.input_records;
        result_.uncertainty.step_outcome_recorded =
            result_.coverage.applied_steps == result_.coverage.decision_verified;
        result_.uncertainty.digest_absent = result_.coverage.digest_records == 0;
        result_.coverage.digest_coverage_complete =
            result_.coverage.digest_verified == result_.coverage.applied_steps;
        result_.uncertainty.digest_coverage_gap =
            result_.coverage.digest_records != 0 &&
            result_.coverage.digest_verified < result_.coverage.applied_steps;
        result_.uncertainty.reservation_id_unverified =
            result_.coverage.digest_verified < result_.coverage.applied_steps;

        // RequireForEveryEvent covers every event actually applied, including an
        // opt-in trailing Input-only. Such an event can never have a StateDigest
        // (a Digest with a pending Decision is rejected earlier as
        // DigestWithoutDecision), so the strict policy must fail closed here
        // instead of letting the Partial Input-only status mask the gap. Keep
        // the observed counters and gap location; do not expose state_view.
        if (options_.digest_policy == DigestPolicy::RequireForEveryEvent &&
            result_.uncertainty.input_only_applied &&
            result_.coverage.digest_verified < result_.coverage.applied_steps) {
            fail(ReplayFailure::DigestCoverageGap, pending_->input.event_seq,
                 pending_->batch, pending_->last_sequence, "digest.coverage",
                 std::to_string(pending_->input.event_seq),
                 std::to_string(last_digest_event_seq_), "input_only_applied");
            return;
        }

        // Status precedence: every hard failure has already returned via fail()
        // or resource_failure(); only non-failed results reach this selection.
        // Partial may cover an unapplied Input-only, TailIncomplete, external
        // latch facts, or a non-required Digest gap. It never covers a
        // DecisionMismatch/ConfigMismatch/DigestCoverageGap failure.
        const bool any_business = result_.coverage.input_records != 0 ||
            result_.coverage.decision_records != 0 || result_.coverage.digest_records != 0;
        if (!any_business) {
            result_.status = tail_incomplete ? ReplayStatus::Partial : ReplayStatus::MarkerOnly;
        } else if (input_only || tail_incomplete || marker_external_latch_ ||
                   result_.uncertainty.digest_coverage_gap) {
            result_.status = ReplayStatus::Partial;
        } else {
            result_.status = ReplayStatus::Complete;
        }

        if (core_) {
            const auto canonical = core_->canonical_state();
            result_.final_canonical_size = canonical.size();
            result_.final_canonical_crc32 = canonical_crc32(canonical);
            result_.state_view = std::make_unique<ReplayStateView>(
                std::move(core_),
                result_.coverage.last_applied_event_seq,
                last_core_sequence_,
                last_ingress_sequence_,
                last_logical_time_);
        }
    }

};

ReplayResult failure_result(ReplayFailure failure, JournalScanStatus scan_status) {
    ReplayResult result;
    result.status = ReplayStatus::Failed;
    result.failure = failure;
    result.diagnostic_only = true;
    result.tail.scan_status = scan_status;
    return result;
}

struct FileReadResult {
    JournalScanStatus status{JournalScanStatus::InvalidHeader};
    std::uint32_t os_error{};
    std::vector<std::byte> bytes;
};

FileReadResult read_journal_file(const std::filesystem::path& path,
                                 const ReplayOptions& options) {
    FileReadResult result;
    const HANDLE handle = CreateFileW(path.c_str(), GENERIC_READ, 0, nullptr,
                                      OPEN_EXISTING,
                                      FILE_ATTRIBUTE_NORMAL | FILE_FLAG_SEQUENTIAL_SCAN,
                                      nullptr);
    if (handle == INVALID_HANDLE_VALUE) {
        result.status = JournalScanStatus::ReadFailed;
        result.os_error = static_cast<std::uint32_t>(GetLastError());
        return result;
    }
    LARGE_INTEGER size{};
    if (!GetFileSizeEx(handle, &size)) {
        result.status = JournalScanStatus::ReadFailed;
        result.os_error = static_cast<std::uint32_t>(GetLastError());
        CloseHandle(handle);
        return result;
    }
    const auto file_bytes = static_cast<std::uint64_t>(size.QuadPart);
    if (file_bytes > static_cast<std::uint64_t>(options.scan_limits.max_file_bytes)) {
        result.status = JournalScanStatus::FileTooLarge;
        CloseHandle(handle);
        return result;
    }
    BY_HANDLE_FILE_INFORMATION info{};
    const bool have_meta = GetFileInformationByHandle(handle, &info) != FALSE;
    const FILETIME write_time = info.ftLastWriteTime;
    try {
        result.bytes.resize(static_cast<std::size_t>(file_bytes));
    } catch (const std::bad_alloc&) {
        result.status = JournalScanStatus::AllocationFailure;
        CloseHandle(handle);
        return result;
    } catch (const std::length_error&) {
        result.status = JournalScanStatus::AllocationFailure;
        CloseHandle(handle);
        return result;
    }
    std::size_t offset{};
    while (offset < result.bytes.size()) {
        const auto chunk = std::min<std::size_t>(result.bytes.size() - offset,
                                                 replay_read_chunk);
        DWORD got{};
        if (!ReadFile(handle, result.bytes.data() + offset,
                      static_cast<DWORD>(chunk), &got, nullptr)) {
            result.status = JournalScanStatus::ReadFailed;
            result.os_error = static_cast<std::uint32_t>(GetLastError());
            CloseHandle(handle);
            return result;
        }
        if (got == 0) {
            result.status = JournalScanStatus::ZeroProgress;
            CloseHandle(handle);
            return result;
        }
        if (static_cast<std::size_t>(got) > chunk) {
            result.status = JournalScanStatus::ReadFailed;
            CloseHandle(handle);
            return result;
        }
        offset += got;
    }
    LARGE_INTEGER final_size{};
    BY_HANDLE_FILE_INFORMATION final_info{};
    const bool stable = GetFileSizeEx(handle, &final_size) != FALSE &&
        GetFileInformationByHandle(handle, &final_info) != FALSE &&
        static_cast<std::uint64_t>(final_size.QuadPart) == file_bytes &&
        have_meta && CompareFileTime(&write_time, &final_info.ftLastWriteTime) == 0;
    CloseHandle(handle);
    if (!stable) {
        result.status = JournalScanStatus::UnstableInput;
        result.bytes.clear();
        return result;
    }
    result.status = JournalScanStatus::Clean;
    return result;
}

} // namespace

ReplayStateView::ReplayStateView(std::unique_ptr<CoreLoop> core,
                                std::uint64_t last_event_seq,
                                std::uint64_t last_core_sequence,
                                std::uint64_t last_ingress_sequence,
                                LogicalTime last_logical_time)
    : core_(std::move(core)),
      canonical_(core_->canonical_state()),
      last_event_seq_(last_event_seq),
      last_core_sequence_(last_core_sequence),
      last_ingress_sequence_(last_ingress_sequence),
      last_logical_time_(last_logical_time) {}

ReplayResult replay_journal_bytes(std::span<const std::byte> bytes,
                                  const ReplayOptions& options) {
    ReplaySession session(options);
    return session.run(bytes);
}

ReplayResult replay_journal_file(const std::filesystem::path& path,
                                 const ReplayOptions& options) {
    auto read = read_journal_file(path, options);
    if (read.status != JournalScanStatus::Clean) {
        const auto failure =
            (read.status == JournalScanStatus::AllocationFailure ||
             read.status == JournalScanStatus::FileTooLarge)
                ? ReplayFailure::ResourceFailure
                : ReplayFailure::JournalScan;
        return failure_result(failure, read.status);
    }
    ReplaySession session(options);
    return session.run(std::span<const std::byte>(read.bytes));
}

#ifdef P03_TESTING
namespace detail {
void replay_fail_next_allocation_for_test(bool enabled) noexcept {
    g_replay_fail_allocation.store(enabled);
}
} // namespace detail
#endif
} // namespace p03
