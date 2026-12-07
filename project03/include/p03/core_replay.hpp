#pragma once
#include "p03/business_journal_codec.hpp"
#include "p03/core.hpp"
#include "p03/journal_scan.hpp"
#include <array>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>

namespace p03 {
// R2-B3B deterministic internal replay. This module only reads journal bytes,
// reconstructs an isolated CoreLoop from the historical RecoveryMarker, and
// compares recorded StepResult/StateDigest facts. It never writes a journal,
// starts a worker/thread, attaches to a production CoreLoop, dispatches, sends,
// clears a latch, reconciles external state, or grants recovery eligibility.

enum class ReplayMode : std::uint8_t {
    EvidenceStrict,               // default: never apply an Input-only transaction
    InternalStateReconstruction   // opt-in: apply at most one trailing Input-only
};

enum class DigestPolicy : std::uint8_t {
    VerifyWhenPresent,            // default: verify Digests that exist; absence is reported
    RequireForEveryEvent          // caller requires a Digest for every applied event,
                                  // including an opt-in trailing Input-only
};

enum class ReplayStatus : std::uint8_t {
    EmptyJournal,   // valid header, no RecoveryMarker; not replayable
    MarkerOnly,     // verified Marker, no business records
    Complete,       // every business event has a verified Decision; no unresolved tail
    Partial,        // verified prefix + unapplied Input-only / TailIncomplete /
                    // non-required Digest coverage gap
    Failed          // integrity, association, decision, digest (including a required
                    // Digest coverage gap), config, or resource failure
};

enum class ReplayFailure : std::uint8_t {
    None,
    JournalScan,
    MissingMarker,
    MarkerLayout,
    MarkerConfig,
    UnsupportedLayout,
    UnsupportedSchema,
    UnknownRecordType,
    UnknownEventKind,
    SequenceGap,
    DuplicateEvent,
    DuplicateRecord,
    DecisionMissing,
    DecisionGap,
    DecisionAssociation,
    DecisionMismatch,
    DigestMismatch,
    DigestWithoutDecision,
    DigestCoverageGap,
    ConfigMismatch,
    IdentityMismatch,
    EpochMismatch,
    ResourceFailure,
    StepException,
    InternalFailure
};

struct ReplayOptions {
    JournalScanLimits scan_limits{};
    ReplayMode mode{ReplayMode::EvidenceStrict};
    DigestPolicy digest_policy{DigestPolicy::VerifyWhenPresent};
    // Optional external pins. Without them, replay proves only that the file is
    // internally self-consistent under CRC32. It does not prove origin,
    // authenticity, anti-tamper, or that the bytes came from the expected
    // process/account. expected_identity pins Header journal/writer epoch,
    // expected_config pins the full Marker config bytes, and expected_run_id
    // pins Marker.run_id; none is mandatory for internal replay.
    std::optional<JournalIdentity> expected_identity{};
    std::optional<CoreConfig> expected_config{};
    std::optional<std::uint64_t> expected_run_id{};
    std::size_t max_diagnostics{16};
};

struct ReplayDiagnostic {
    ReplayFailure failure{ReplayFailure::None};
    std::uint64_t event_seq{};
    std::uint64_t journal_batch{};
    std::uint64_t journal_record_seq{};
    std::string field;
    std::string recorded;
    std::string replayed;
    std::string detail;
};

struct ReplayMarkerInfo {
    bool present{};
    std::uint64_t batch{};
    std::uint64_t record_seq{};
    std::uint64_t run_id{};
    std::uint64_t initial_event_seq{};
    std::uint32_t initial_canonical_crc32{};
    std::uint32_t config_digest{};
    std::uint64_t recovery_epoch{};
    std::uint64_t loss_generation{};
    std::uint64_t latch_version{};
    bool config_crc_ok{};
    bool config_digest_ok{};
    bool initial_crc_ok{};
    bool config_constructs_core{};
};

struct ReplayCoverage {
    std::uint64_t first_event_seq{};
    std::uint64_t last_verified_event_seq{};
    std::uint64_t last_applied_event_seq{};
    std::uint64_t input_records{};
    std::uint64_t decision_records{};
    std::uint64_t digest_records{};
    std::uint64_t applied_steps{};
    std::uint64_t decision_verified{};
    std::uint64_t digest_verified{};
    // True when every Input discovered in the verified prefix has a verified
    // Decision. Vacuously true when no Input exists (MarkerOnly). It does not
    // claim journal or external completeness; use status/tail for that.
    bool decisions_complete{};
    bool digest_coverage_complete{};
    std::optional<std::pair<std::uint64_t, std::uint64_t>> unverified_event_range{};
};

struct ReplayTailInfo {
    JournalScanStatus scan_status{JournalScanStatus::InvalidHeader};
    JournalScanTail scan_tail{JournalScanTail::Unknown};
    std::size_t complete_bytes{};
    std::size_t scanned_bytes{};
    std::uint64_t verified_sequence{};
    std::optional<JournalScanFailure> first_failure{};
    bool tail_may_contain_decision{};
};

struct ReplayUncertainty {
    bool input_only_tail{};
    bool input_only_applied{};
    bool decision_missing{};
    bool step_outcome_recorded{};
    bool input_may_be_unstepped_or_stepped{};
    bool tail_incomplete{};
    bool digest_absent{};
    bool digest_coverage_gap{};        // a required/applied event lacks a Digest
    bool reservation_id_unverified{};
    bool durable_ack_not_reconstructible{};
    bool external_truth_unverified{};
    bool marker_external_latch_state_present{};
    // Set only after finalize() is reached (MarkerOnly/Complete/Partial). It is
    // false for EmptyJournal and for failures that stop before finalize; those
    // results are diagnostic_only and expose no state_view.
    bool needs_external_reconciliation{};
};

// Read-only access to the isolated replay CoreLoop. No mutable CoreState, no
// CoreLoop handle, and no attach/restore/dispatch API are exposed.
class ReplayStateView {
public:
    ReplayStateView(std::unique_ptr<CoreLoop> core,
                    std::uint64_t last_event_seq,
                    std::uint64_t last_core_sequence,
                    std::uint64_t last_ingress_sequence,
                    LogicalTime last_logical_time);
    ReplayStateView(const ReplayStateView&) = delete;
    ReplayStateView& operator=(const ReplayStateView&) = delete;

    [[nodiscard]] const CoreState& state() const noexcept { return core_->state(); }
    [[nodiscard]] const CoreConfig& config() const noexcept { return core_->config(); }
    [[nodiscard]] const BusinessScope& scope() const noexcept { return core_->scope(); }
    [[nodiscard]] std::string_view canonical_state() const noexcept { return canonical_; }
    [[nodiscard]] std::uint64_t last_event_seq() const noexcept { return last_event_seq_; }
    [[nodiscard]] std::uint64_t last_core_sequence() const noexcept { return last_core_sequence_; }
    [[nodiscard]] std::uint64_t last_ingress_sequence() const noexcept { return last_ingress_sequence_; }
    [[nodiscard]] LogicalTime last_logical_time() const noexcept { return last_logical_time_; }

private:
    std::unique_ptr<CoreLoop> core_;
    std::string canonical_;
    std::uint64_t last_event_seq_{};
    std::uint64_t last_core_sequence_{};
    std::uint64_t last_ingress_sequence_{};
    LogicalTime last_logical_time_{};
};

class ReplayResult {
public:
    ReplayResult() = default;
    ReplayResult(ReplayResult&&) noexcept = default;
    ReplayResult& operator=(ReplayResult&&) noexcept = default;
    ReplayResult(const ReplayResult&) = delete;
    ReplayResult& operator=(const ReplayResult&) = delete;

    ReplayStatus status{ReplayStatus::Failed};
    ReplayFailure failure{ReplayFailure::None};
    // File-declared identity facts, not external authentication or provenance.
    JournalIdentity journal_identity{};
    WriterEpoch writer_epoch{};
    ReplayMarkerInfo marker{};
    ReplayCoverage coverage{};
    ReplayTailInfo tail{};
    ReplayUncertainty uncertainty{};
    std::array<ReplayDiagnostic, 16> diagnostics{};
    std::size_t diagnostic_count{};
    std::size_t diagnostic_total{};
    std::uint64_t final_canonical_size{};
    std::uint32_t final_canonical_crc32{};
    bool external_effects{false};          // always false
    bool certificate_generated{false};     // always false
    bool dispatch_gate_touched{false};     // always false
    bool diagnostic_only{false};           // true on Failed; never a recovery input
    std::unique_ptr<ReplayStateView> state_view{};
};

// Pure in-memory replay. The span must remain alive for the call only.
[[nodiscard]] ReplayResult replay_journal_bytes(std::span<const std::byte>,
                                                const ReplayOptions& = {});
// Read-only, bounded, stable single read; the same buffer is scanned and decoded.
[[nodiscard]] ReplayResult replay_journal_file(const std::filesystem::path&,
                                               const ReplayOptions& = {});

#ifdef P03_TESTING
namespace detail {
// Test-only fault seam. Compiled out of production persistence builds.
void replay_fail_next_allocation_for_test(bool enabled = true) noexcept;
} // namespace detail
#endif
} // namespace p03
