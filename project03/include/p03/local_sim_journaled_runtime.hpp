#pragma once
// R4 LocalSim journaled trading runtime: JournalCoordinator (real journal) +
// JournaledDispatchGate (ACK/recovery/kill/fence) + LocalSimVenue. It is a
// simulation-only loop; no CTP, real send, or production certificate.
#include "p03/journal_coordinator.hpp"
#include "p03/journaled_dispatch_gate.hpp"
#include "p03/local_sim.hpp"
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace p03 {

struct LocalSimJournaledProfile {
    std::string simulation_profile{std::string(local_sim_dispatch_profile)};
    std::string simulation_session{"localsim.session.1"};
    std::uint64_t session_epoch{1};
    std::uint64_t dispatch_epoch{1};
    LogicalTime authorization_ttl{5000};
    RecoveryEpoch recovery_epoch{1};
    LossGeneration loss_generation{};
    GateLatchVersion latch_version{1};
    std::string run_id{"localsim-run"};
};

struct LocalSimJournaledConfig {
    CoreConfig core;
    SimConfig peer;
    LocalSimJournaledProfile profile;
    std::size_t capacity{64};
    std::shared_ptr<detail::JournalFileIo> journal_io;
};

class LocalSimJournaledRuntime {
public:
    struct OrderTiming {
        std::uint64_t total_ns{};
        std::uint64_t journal_input_ns{};
        std::uint64_t gate_update_ns{};
        std::uint64_t gate_enqueue_ns{};
        std::uint64_t gate_claim_ns{};
        std::uint64_t gate_commit_ns{};
        std::uint64_t venue_call_ns{};
        std::uint64_t report_ns{};
    };

    struct OrderResult {
        Error error{Error::None};
        std::optional<OrderId> order;
        std::optional<DispatchPermitId> permit;
        SimReply venue_reply;
        std::vector<StepExecutionResult> reports;
        bool called{};
        bool unknown{};
        JournaledGateReason gate_reason{JournaledGateReason::None};
        std::string detail;
        OrderTiming timing;
    };

    explicit LocalSimJournaledRuntime(LocalSimJournaledConfig);
    LocalSimJournaledRuntime(const LocalSimJournaledRuntime&) = delete;
    LocalSimJournaledRuntime& operator=(const LocalSimJournaledRuntime&) = delete;

    [[nodiscard]] Error start(std::filesystem::path journal_path);
    [[nodiscard]] StepExecutionResult reference_mark(Ticks price, LogicalTime at);
    [[nodiscard]] OrderResult submit_order(const SubmitOrder& order, LogicalTime at);
    [[nodiscard]] OrderResult cancel(OrderId order, CancelActionId action, LogicalTime at);
    [[nodiscard]] OrderResult execute_fill(OrderId order, std::string trade_id, Lots quantity,
                                           Ticks price, LogicalTime at);
    [[nodiscard]] StepExecutionResult kill(LogicalTime at);
    [[nodiscard]] Error shutdown();
    [[nodiscard]] SimQueryResult query(QueryId query) const;
    [[nodiscard]] JournaledGateSnapshot gate_snapshot() const;
    // Read-only diagnostic snapshot of coordinator/worker progress and bounded queues.
    // It does not grant dispatch authority or mutate any business state.
    [[nodiscard]] CoordinatorSnapshot coordinator_snapshot() const;
    [[nodiscard]] const JournaledDispatchGate& gate() const noexcept { return gate_; }
    [[nodiscard]] const LocalSimVenue& venue() const noexcept { return venue_; }
    [[nodiscard]] const std::filesystem::path& journal_path() const noexcept {
        return journal_path_;
    }

private:
    [[nodiscard]] Error update_gate_evidence();
    [[nodiscard]] r3::CertificateEvidenceFence make_fence(
        const CoordinatorSnapshot& snapshot) const;
    [[nodiscard]] std::optional<DispatchAuthorizationFact> make_authorization(
        const StepExecutionResult& result, OrderId order, LogicalTime at,
        const CoordinatorSnapshot& snapshot, bool cancel) const;
    [[nodiscard]] Error apply_reports(const SimReply& reply, LogicalTime at,
                                      std::vector<StepExecutionResult>& results);

    LocalSimJournaledConfig config_;
    JournalIdentity journal_identity_;
    RunId run_;
    BusinessScope scope_;
    StrategyId strategy_;
    std::filesystem::path journal_path_;
    JournalCoordinator coordinator_;
    LocalSimVenue venue_;
    JournaledDispatchGate gate_;
    bool started_{};
};

} // namespace p03
