#pragma once
// R4 JournaledDispatchGate. It is a simulation-capable gate with no SDK/CTP or
// real send path. Production authorization requires a valid RecoveryCertificate
// (not issuable in this project phase); simulation authorization is explicitly
// LocalSim-only, non-production and cannot be accepted by a production endpoint.
#include "p03/dispatch_facts.hpp"
#include "p03/journal_worker.hpp"
#include "p03/r3_certificate_candidate.hpp"
#include <array>
#include <cstdint>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>

namespace p03 {

inline constexpr std::string_view local_sim_dispatch_profile = "p03.localsim.v1";

enum class DispatchEndpointKind { LocalSimulation, CtpProduction };
[[nodiscard]] std::string_view dispatch_endpoint_kind_name(DispatchEndpointKind) noexcept;

enum class JournaledGateReason {
    None,
    ProductionCertificateUnavailable,
    SimulationAuthorizationRequired,
    WrongEnvironment,
    WrongIdentity,
    JournalNotAcknowledged,
    JournalFaulted,
    WorkerNotRunning,
    DecisionNotDurable,
    KillActive,
    LatchMismatch,
    LossMismatch,
    RecoveryMismatch,
    EvidenceFenceMissing,
    EvidenceFenceMismatch,
    Expired,
    Duplicate,
    Capacity,
    Closed,
    Blocked,
    InvalidInput,
    UnknownSend
};
[[nodiscard]] std::string_view journaled_gate_reason_name(JournaledGateReason) noexcept;

struct JournaledGateDecision {
    Error error{Error::None};
    JournaledGateReason reason{JournaledGateReason::None};
    std::optional<DispatchPermitId> permit;
};

struct SimulationDispatchAuthorization {
    std::uint32_t schema_version{1};
    DispatchAuthorizationFact authorization;
    std::string simulation_profile;
    std::string simulation_session;
    RecoveryEpoch recovery_epoch;
    LossGeneration loss_generation;
    GateLatchVersion latch_version;
    r3::CertificateEvidenceFence evidence_fence;
    bool cancel{false};
    bool simulation_only{true};
    bool production_trust{false};
    [[nodiscard]] Error validate_shape() const noexcept;
};

struct JournaledGateConfig {
    std::uint64_t instance{};
    RunId run;
    BusinessScope scope;
    StrategyId strategy;
    DispatchEpoch dispatch_epoch{1};
    DispatchEndpointKind endpoint{DispatchEndpointKind::CtpProduction};
    std::string simulation_profile;
    std::string simulation_session;
    JournalIdentity journal_identity;
    std::size_t capacity{64};
};

struct JournaledGateJournalEvidence {
    JournalIdentity identity;
    JournalWorkerState worker_state{JournalWorkerState::Running};
    bool faulted{};
    std::uint64_t snapshot_version{};
    std::uint64_t acknowledged_sequence{};
    std::uint64_t durable_sequence{};
    std::optional<JournalBatchBoundary> last_decision_boundary;
};

struct JournaledGateRecoveryEvidence {
    RecoveryEpoch recovery_epoch;
    LossGeneration loss_generation;
    GateLatchVersion latch_version;
    bool kill_active{};
    bool production_certificate_valid{};
    r3::CertificateEvidenceFence fence;
};

struct JournaledGatePermitSnapshot {
    DispatchPermitId permit;
    DispatchAuthorizationFact authorization;
    DispatchPermitState state{DispatchPermitState::Queued};
    bool cancel{};
    bool simulation{};
    bool unknown_after_commit{};
    Error call_error{Error::None};
};

struct JournaledGateSnapshot {
    bool open{};
    bool kill_active{};
    bool journal_faulted{};
    DispatchEpoch epoch;
    RecoveryEpoch recovery_epoch;
    LossGeneration loss_generation;
    GateLatchVersion latch_version;
    std::size_t queued{};
    std::size_t claimed{};
    std::size_t committed{};
    std::size_t returned{};
    std::size_t aborted{};
    std::size_t unknown{};
    std::size_t total{};
};

class JournaledDispatchGate {
public:
    explicit JournaledDispatchGate(JournaledGateConfig);
    JournaledDispatchGate(const JournaledDispatchGate&) = delete;
    JournaledDispatchGate& operator=(const JournaledDispatchGate&) = delete;

    // Production path is intentionally blocked until a valid
    // RecoveryCertificate type and issuer exist. Candidate is not accepted.
    [[nodiscard]] JournaledGateDecision enqueue_production(
        const DispatchAuthorizationFact&);
    [[nodiscard]] JournaledGateDecision enqueue_simulation(
        const SimulationDispatchAuthorization&);
    [[nodiscard]] Error update_evidence(const JournaledGateJournalEvidence&,
                                        const JournaledGateRecoveryEvidence&);
    [[nodiscard]] Error claim(DispatchPermitId, LogicalTime now);
    [[nodiscard]] Error try_commit_call(DispatchPermitId, LogicalTime now);
    [[nodiscard]] Error call_returned(DispatchPermitId, Error call_error = Error::None);
    [[nodiscard]] Error mark_call_unknown(DispatchPermitId);
    [[nodiscard]] Error abort_before_call(DispatchPermitId);
    void kill();
    [[nodiscard]] JournaledGateSnapshot snapshot() const;
    [[nodiscard]] std::optional<JournaledGatePermitSnapshot> permit(DispatchPermitId) const;
    [[nodiscard]] bool kill_active() const;
    [[nodiscard]] JournaledGateReason last_reason() const;

private:
    struct Slot {
        DispatchPermitId id;
        DispatchAuthorizationFact authorization;
        DispatchPermitState state{DispatchPermitState::Queued};
        bool simulation{};
        std::optional<SimulationDispatchAuthorization> simulation_authorization;
        bool cancel{};
        bool unknown_after_commit{};
        Error call_error{Error::None};
    };
    [[nodiscard]] Error eligibility_locked(const Slot&, LogicalTime now,
                                           JournaledGateReason& reason) const;
    [[nodiscard]] Slot* find_locked(DispatchPermitId);
    [[nodiscard]] const Slot* find_locked(DispatchPermitId) const;
    [[nodiscard]] JournaledGateDecision enqueue_locked(
        const DispatchAuthorizationFact&, bool simulation, bool cancel);
    [[nodiscard]] bool fence_valid(const r3::CertificateEvidenceFence&) const noexcept;
    [[nodiscard]] bool fence_equal(const r3::CertificateEvidenceFence&,
                                   const r3::CertificateEvidenceFence&) const noexcept;
    void kill_locked();

    JournaledGateConfig config_;
    mutable std::mutex mutex_;
    std::array<std::optional<Slot>, 64> slots_{};
    std::size_t count_{};
    bool open_{};
    bool kill_active_{};
    bool journal_faulted_{};
    DispatchEpoch epoch_;
    JournaledGateJournalEvidence journal_;
    JournaledGateRecoveryEvidence recovery_;
    bool evidence_present_{};
    mutable JournaledGateReason last_reason_{JournaledGateReason::None};
};

} // namespace p03

