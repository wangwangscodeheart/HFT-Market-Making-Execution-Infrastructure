#pragma once
#include "p03/business_journal_codec.hpp"
#include "p03/core.hpp"
#include "p03/journal_worker.hpp"
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <variant>

namespace p03 {

enum class CoordinatorState : std::uint8_t {
    Uninitialized,
    Ready,
    InputAdmitted,
    InputDurablePublished,
    InputAcknowledged,
    StepApplied,
    DecisionPending,
    DecisionDurable,
    Faulted,
    Stopped
};

enum class CoordinatorError : std::uint8_t {
    None,
    NotInitialized,
    AlreadyProcessing,
    EncodeInputFailed,
    AdmissionRejected,
    AdmissionQueueFull,
    AdmissionPoisoned,
    AdmissionStopped,
    AdmissionCapacityExceeded,
    WaitDurableTimeout,
    WaitDurableWorkerFaulted,
    WaitDurableWorkerStopped,
    WaitDurableIdentityMismatch,
    AcknowledgeFailed,
    AcknowledgeWrongIdentity,
    AcknowledgeWrongEpoch,
    AcknowledgeInvalidBoundary,
    AcknowledgeFutureBoundary,
    AcknowledgeNotDurable,
    AcknowledgeStale,
    AcknowledgeDuplicate,
    StepFailed,
    StepError,
    EncodeDecisionFailed,
    DecisionAdmissionRejected,
    DecisionAdmissionQueueFull,
    DecisionAdmissionPoisoned,
    DecisionAdmissionStopped,
    DecisionAdmissionCapacityExceeded,
    StateDigestEncodeFailed,
    StateDigestAdmissionRejected,
    ConfigMismatch,
    InvalidConfig,
    InvalidLogicalTime,
    InternalError,
    // Coordinator is not running (clean shutdown). Distinct from a Worker fault.
    Stopped
};

#ifdef P03_TESTING
// Test-only observation seam. It is compiled only into P03_TESTING builds and is
// empty by default, so production behavior, write order and linearization are
// unchanged. The hook is invoked at existing stage boundaries; it must not mutate
// Coordinator state. B4B uses it to freeze a producer at deterministic crash points.
struct CoordinatorCheckpointFacts {
    const char* stage{};
    std::uint64_t event_seq{};
    bool input_durable{};
    bool input_acknowledged{};
    bool step_applied{};
    bool decision_durable{};
    bool state_digest_durable{};
    std::uint64_t core_sequence{};
    std::uint64_t ingress_sequence{};
    std::string canonical_state;
};
using CoordinatorCheckpointHook = std::function<void(const CoordinatorCheckpointFacts&)>;
#endif

struct CoordinatorConfig {
    JournalWorkerConfig worker_config;
    std::chrono::milliseconds durable_wait_timeout{5000};
    std::chrono::milliseconds ack_wait_timeout{1000};
    std::chrono::milliseconds decision_wait_timeout{5000};
    bool require_state_digest_per_step{false};
#ifdef P03_TESTING
    CoordinatorCheckpointHook checkpoint_hook;
#endif
};

struct StepExecutionResult {
    CoordinatorError error{CoordinatorError::None};
    CoordinatorState state{CoordinatorState::Uninitialized};
    std::uint64_t event_seq{};
    std::uint64_t input_batch{};
    std::uint64_t input_last_sequence{};
    StepResult step_result;
    std::optional<BusinessDecision> decision;
    std::optional<BusinessStateDigest> state_digest;
    // Per-stage facts: once true they remain true in the result even when a later
    // stage fails. They describe what actually happened, not just the final state.
    bool input_durable{false};
    bool input_acknowledged{false};
    bool step_applied{false};
    bool decision_durable{false};
    bool state_digest_durable{false};
    std::string diagnostics;
};

struct CoordinatorSnapshot {
    CoordinatorState state{CoordinatorState::Uninitialized};
    CoordinatorError last_error{CoordinatorError::None};
    std::uint64_t next_event_seq{1};
    std::uint64_t last_acknowledged_event_seq{};
    std::uint64_t last_completed_event_seq{};
    std::optional<JournalBatchBoundary> last_input_boundary;
    std::optional<JournalBatchBoundary> last_decision_boundary;
    std::optional<JournalBatchBoundary> last_state_digest_boundary;
    JournalWorkerSnapshot worker_snapshot;
    std::string diagnostics;
};

class JournalCoordinator {
public:
    explicit JournalCoordinator(const CoreConfig& config,
                                CoordinatorConfig coordinator_config = {});
    JournalCoordinator(const JournalCoordinator&) = delete;
    JournalCoordinator& operator=(const JournalCoordinator&) = delete;

    ~JournalCoordinator() noexcept;

    CoordinatorError initialize(std::filesystem::path journal_path);
    StepExecutionResult submit(const BusinessEvent& event, LogicalTime logical_time);
    CoordinatorSnapshot snapshot() const;
    bool wait_for_decision_durable(std::uint64_t event_seq, std::chrono::steady_clock::time_point deadline);
    bool wait_for_state_digest_durable(std::uint64_t through_event_seq, std::chrono::steady_clock::time_point deadline);
    JournalWorkerStopResult shutdown();

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace p03