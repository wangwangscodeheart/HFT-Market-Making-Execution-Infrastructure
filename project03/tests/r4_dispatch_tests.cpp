#include "test.hpp"
#include "r2b4b_common.hpp"
#include "p03/journaled_dispatch_gate.hpp"
#include "p03/local_sim_journaled_runtime.hpp"
#include <chrono>
#include <filesystem>
#include <string>
#include <variant>
#include <fstream>
#include <thread>
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <vector>

using namespace p03;

namespace {

struct TestDir {
    std::filesystem::path root;
    TestDir() {
        static std::size_t serial{};
        const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
        root = std::filesystem::temp_directory_path() /
            ("p03_r4_" + std::to_string(stamp) + "_" + std::to_string(++serial));
        std::filesystem::create_directories(root);
    }
    ~TestDir() {
        std::error_code error;
        std::filesystem::remove_all(root, error);
    }
    [[nodiscard]] std::filesystem::path journal() const { return root / "case.journal"; }
};

CoreConfig sim_core() {
    auto config = r2b4b::config();
    config.trade_evidence_mode = TradeEvidenceMode::Simulator;
    config.anchor.booked = {0, 0, 0, 0};
    return config;
}

SimConfig sim_peer(const CoreConfig& core) {
    SimConfig peer;
    peer.account = core.anchor.account;
    peer.rules.instrument = core.contract.instrument;
    peer.rules.exchange = core.contract.exchange;
    peer.rules.day = core.anchor.day;
    peer.rules.low = core.contract.low;
    peer.rules.high = core.contract.high;
    peer.rules.tick_step = core.contract.tick_step;
    peer.rules.min_lots = core.contract.min_lots;
    peer.rules.max_lots = core.contract.max_lots;
    peer.rules.lot_step = core.contract.lot_step;
    peer.initial_positions = {0, 0, 0, 0};
    peer.initial_budget = 1'000'000;
    peer.opening_margin_per_lot = 100;
    peer.fee_per_lot = 2;
    peer.model_epoch = 1;
    return peer;
}

LocalSimJournaledConfig runtime_config() {
    CoreConfig core = sim_core();
    LocalSimJournaledConfig config{std::move(core), sim_peer(sim_core())};
    config.core = sim_core();
    config.peer = sim_peer(config.core);
    config.profile.simulation_profile = std::string(local_sim_dispatch_profile);
    config.profile.simulation_session = "localsim.session.1";
    config.profile.session_epoch = 1;
    config.profile.dispatch_epoch = 1;
    config.profile.authorization_ttl = 5000;
    config.profile.recovery_epoch = RecoveryEpoch{1};
    config.profile.loss_generation = LossGeneration{};
    config.profile.latch_version = GateLatchVersion{1};
    config.profile.run_id = "localsim-run";
    config.capacity = 64;
    return config;
}

BusinessScope gate_scope() {
    const auto core = sim_core();
    return BusinessScope{core.anchor.account, core.contract.key(), core.anchor.day,
                         core.anchor.epoch};
}

JournalIdentity gate_journal() {
    return JournalIdentity{JournalId{"p03.journal.7"}, WriterEpoch{1}};
}

r3::CertificateEvidenceFence gate_fence() {
    const auto core = sim_core();
    r3::CertificateEvidenceFence fence;
    fence.journal = gate_journal();
    fence.run = RunId{"localsim-run"};
    fence.account = r3b0::ExternalAccountIdentity{"acct", "LOCAL", "LocalSim"};
    fence.day = core.anchor.day;
    fence.contracts = {core.contract.key()};
    fence.recovery_epoch = RecoveryEpoch{1};
    fence.loss_generation = LossGeneration{};
    fence.latch_version = GateLatchVersion{1};
    fence.last_event_seq = 0;
    fence.last_core_sequence = 0;
    fence.last_ingress_sequence = 0;
    fence.coverage_version = 1;
    fence.observation_version = 1;
    fence.profile_version = std::string(local_sim_dispatch_profile);
    fence.source_session = SourceSessionIdentity{std::string(local_sim_dispatch_profile),
                                                 "localsim.session.1", 1};
    fence.valid_until = 0;
    return fence;
}

JournaledGateConfig gate_config(std::size_t capacity = 64) {
    const auto core = sim_core();
    JournaledGateConfig config;
    config.instance = core.instance;
    config.run = RunId{"localsim-run"};
    config.scope = gate_scope();
    config.strategy = core.strategy;
    config.dispatch_epoch = DispatchEpoch{1};
    config.endpoint = DispatchEndpointKind::LocalSimulation;
    config.simulation_profile = std::string(local_sim_dispatch_profile);
    config.simulation_session = "localsim.session.1";
    config.journal_identity = gate_journal();
    config.capacity = capacity;
    return config;
}

JournaledGateJournalEvidence gate_journal_evidence(std::uint64_t ack = 10,
                                                    std::uint64_t durable = 10,
                                                    std::uint64_t decision = 10) {
    JournaledGateJournalEvidence evidence;
    evidence.identity = gate_journal();
    evidence.worker_state = JournalWorkerState::Running;
    evidence.faulted = false;
    evidence.snapshot_version = 1;
    evidence.acknowledged_sequence = ack;
    evidence.durable_sequence = durable;
    evidence.last_decision_boundary = JournalBatchBoundary{
        gate_journal(), JournalBatchNumber{1}, JournalSequence{1}, JournalSequence{decision},
        JournalSequence{0}};
    return evidence;
}

JournaledGateRecoveryEvidence gate_recovery_evidence(
    std::optional<r3::CertificateEvidenceFence> fence = std::nullopt) {
    JournaledGateRecoveryEvidence evidence;
    evidence.recovery_epoch = RecoveryEpoch{1};
    evidence.loss_generation = LossGeneration{};
    evidence.latch_version = GateLatchVersion{1};
    evidence.kill_active = false;
    evidence.production_certificate_valid = false;
    evidence.fence = fence ? *fence : gate_fence();
    return evidence;
}

DispatchAuthorizationFact gate_auth(std::uint64_t seq = 1, LogicalTime expires = 1000) {
    const auto core = sim_core();
    DispatchAuthorizationFact fact;
    fact.authorization = DispatchAuthorizationId{core.instance, seq};
    fact.command = CommandId{core.instance, seq};
    fact.order = OrderId{core.instance, seq};
    fact.reservation = ReservationId{core.instance, seq + 1};
    fact.run = RunId{"localsim-run"};
    fact.scope = gate_scope();
    fact.dispatch_epoch = DispatchEpoch{1};
    fact.required_prefix = RequiredJournalPrefix{gate_journal(), JournalSequence{10}};
    fact.expires_at = expires;
    fact.strategy = core.strategy;
    return fact;
}

SimulationDispatchAuthorization simulation_auth(std::optional<DispatchAuthorizationFact> auth =
                                                    std::nullopt) {
    SimulationDispatchAuthorization simulation;
    simulation.authorization = auth ? *auth : gate_auth();
    simulation.simulation_profile = std::string(local_sim_dispatch_profile);
    simulation.simulation_session = "localsim.session.1";
    simulation.recovery_epoch = RecoveryEpoch{1};
    simulation.loss_generation = LossGeneration{};
    simulation.latch_version = GateLatchVersion{1};
    simulation.evidence_fence = gate_fence();
    simulation.simulation_only = true;
    simulation.production_trust = false;
    return simulation;
}

SubmitOrder buy_order(Lots quantity = 1, Ticks price = 4000) {
    auto event = r2b4b::submit_order_event();
    auto order = std::get<SubmitOrder>(event);
    order.intent.quantity = quantity;
    order.intent.price = price;
    return order;
}

} // namespace

TEST_CASE(R4_gate_simulation_authorization_and_journal_ack) {
    JournaledDispatchGate gate(gate_config());
    CHECK(gate.update_evidence(gate_journal_evidence(), gate_recovery_evidence()) == Error::None);
    const auto enqueued = gate.enqueue_simulation(simulation_auth());
    CHECK(enqueued.error == Error::None);
    CHECK(enqueued.permit.has_value());
    CHECK(gate.claim(*enqueued.permit, 100) == Error::None);
    CHECK(gate.try_commit_call(*enqueued.permit, 100) == Error::None);
    CHECK(gate.call_returned(*enqueued.permit) == Error::None);
    const auto state = gate.permit(*enqueued.permit);
    CHECK(state.has_value());
    CHECK(state->state == DispatchPermitState::CallReturned);
    CHECK(gate.snapshot().returned == 1);

    auto missing_ack_gate = JournaledDispatchGate(gate_config());
    CHECK(missing_ack_gate.update_evidence(gate_journal_evidence(9, 10, 10),
                                           gate_recovery_evidence()) == Error::None);
    const auto missing_ack = missing_ack_gate.enqueue_simulation(simulation_auth());
    CHECK(missing_ack.permit.has_value());
    CHECK(missing_ack_gate.claim(*missing_ack.permit, 100) == Error::Blocked);
    CHECK(missing_ack_gate.last_reason() == JournaledGateReason::JournalNotAcknowledged);

    auto decision_gate = JournaledDispatchGate(gate_config());
    CHECK(decision_gate.update_evidence(gate_journal_evidence(10, 10, 11),
                                        gate_recovery_evidence()) == Error::None);
    const auto decision_permit = decision_gate.enqueue_simulation(simulation_auth());
    CHECK(decision_permit.permit.has_value());
    CHECK(decision_gate.claim(*decision_permit.permit, 100) == Error::Blocked);
    CHECK(decision_gate.last_reason() == JournaledGateReason::DecisionNotDurable);

    auto fault_gate = JournaledDispatchGate(gate_config());
    auto fault_journal = gate_journal_evidence();
    fault_journal.worker_state = JournalWorkerState::Faulted;
    fault_journal.faulted = true;
    CHECK(fault_gate.update_evidence(fault_journal, gate_recovery_evidence()) == Error::Halted);
    CHECK(!fault_gate.snapshot().open);
    const auto fault_permit = fault_gate.enqueue_simulation(simulation_auth());
    CHECK(fault_permit.error != Error::None);
}

TEST_CASE(R4_gate_duplicate_claim_capacity_and_expiry) {
    JournaledDispatchGate gate(gate_config(1));
    CHECK(gate.update_evidence(gate_journal_evidence(), gate_recovery_evidence()) == Error::None);
    const auto first = gate.enqueue_simulation(simulation_auth());
    CHECK(first.error == Error::None);
    const auto second = gate.enqueue_simulation(simulation_auth(gate_auth(2)));
    CHECK(second.error == Error::Capacity);
    CHECK(second.reason == JournaledGateReason::Capacity);
    CHECK(gate.claim(*first.permit, 100) == Error::None);
    CHECK(gate.claim(*first.permit, 100) == Error::Duplicate);
    CHECK(gate.try_commit_call(*first.permit, 100) == Error::None);
    CHECK(gate.try_commit_call(*first.permit, 100) == Error::Blocked);

    JournaledDispatchGate expiry_gate(gate_config());
    CHECK(expiry_gate.update_evidence(gate_journal_evidence(), gate_recovery_evidence()) ==
          Error::None);
    const auto expiry = expiry_gate.enqueue_simulation(simulation_auth(gate_auth(1, 50)));
    CHECK(expiry_gate.claim(*expiry.permit, 51) == Error::Blocked);
    CHECK(expiry_gate.last_reason() == JournaledGateReason::Expired);
}

TEST_CASE(R4_gate_kill_claim_linearization_and_unknown_commit) {
    JournaledDispatchGate before(gate_config());
    CHECK(before.update_evidence(gate_journal_evidence(), gate_recovery_evidence()) == Error::None);
    const auto queued = before.enqueue_simulation(simulation_auth());
    before.kill();
    CHECK(before.claim(*queued.permit, 100) == Error::Halted);
    CHECK(before.snapshot().kill_active);
    CHECK(before.snapshot().aborted == 1);

    JournaledDispatchGate during(gate_config());
    CHECK(during.update_evidence(gate_journal_evidence(), gate_recovery_evidence()) == Error::None);
    const auto claimed = during.enqueue_simulation(simulation_auth());
    CHECK(during.claim(*claimed.permit, 100) == Error::None);
    during.kill();
    CHECK(during.try_commit_call(*claimed.permit, 100) == Error::Blocked);
    const auto aborted = during.permit(*claimed.permit);
    CHECK(aborted.has_value());
    CHECK(aborted->state == DispatchPermitState::AbortedBeforeCall);

    JournaledDispatchGate after(gate_config());
    CHECK(after.update_evidence(gate_journal_evidence(), gate_recovery_evidence()) == Error::None);
    const auto committed = after.enqueue_simulation(simulation_auth());
    CHECK(after.claim(*committed.permit, 100) == Error::None);
    CHECK(after.try_commit_call(*committed.permit, 100) == Error::None);
    after.kill();
    const auto in_flight = after.permit(*committed.permit);
    CHECK(in_flight.has_value());
    CHECK(in_flight->state == DispatchPermitState::CallCommitted);
    CHECK(in_flight->unknown_after_commit);
    CHECK(after.snapshot().unknown == 1);
    CHECK(after.mark_call_unknown(*committed.permit) == Error::None);
    CHECK(after.call_returned(*committed.permit, Error::Blocked) == Error::None);
    const auto returned = after.permit(*committed.permit);
    CHECK(returned->state == DispatchPermitState::CallReturned);
    CHECK(returned->call_error == Error::Blocked);
    CHECK(after.try_commit_call(*committed.permit, 100) == Error::Blocked);
}

TEST_CASE(R4_gate_generation_fence_and_environment_fail_closed) {
    JournaledDispatchGate gate(gate_config());
    auto recovery = gate_recovery_evidence();
    recovery.recovery_epoch = RecoveryEpoch{2};
    CHECK(gate.update_evidence(gate_journal_evidence(), recovery) == Error::None);
    auto permit = gate.enqueue_simulation(simulation_auth());
    CHECK(gate.claim(*permit.permit, 100) == Error::Blocked);
    CHECK(gate.last_reason() == JournaledGateReason::RecoveryMismatch);

    auto loss_gate = JournaledDispatchGate(gate_config());
    auto loss_recovery = gate_recovery_evidence();
    loss_recovery.loss_generation = LossGeneration{1};
    CHECK(loss_gate.update_evidence(gate_journal_evidence(), loss_recovery) == Error::None);
    permit = loss_gate.enqueue_simulation(simulation_auth());
    CHECK(loss_gate.claim(*permit.permit, 100) == Error::Blocked);
    CHECK(loss_gate.last_reason() == JournaledGateReason::LossMismatch);

    auto latch_gate = JournaledDispatchGate(gate_config());
    auto latch_recovery = gate_recovery_evidence();
    latch_recovery.latch_version = GateLatchVersion{2};
    CHECK(latch_gate.update_evidence(gate_journal_evidence(), latch_recovery) == Error::None);
    permit = latch_gate.enqueue_simulation(simulation_auth());
    CHECK(latch_gate.claim(*permit.permit, 100) == Error::Blocked);
    CHECK(latch_gate.last_reason() == JournaledGateReason::LatchMismatch);

    auto fence_gate = JournaledDispatchGate(gate_config());
    auto changed_fence = gate_fence();
    changed_fence.last_event_seq = 1;
    CHECK(fence_gate.update_evidence(gate_journal_evidence(),
                                     gate_recovery_evidence(changed_fence)) == Error::None);
    permit = fence_gate.enqueue_simulation(simulation_auth());
    CHECK(fence_gate.claim(*permit.permit, 100) == Error::Blocked);
    CHECK(fence_gate.last_reason() == JournaledGateReason::EvidenceFenceMismatch);

    auto ctp_config = gate_config();
    ctp_config.endpoint = DispatchEndpointKind::CtpProduction;
    JournaledDispatchGate ctp_gate(ctp_config);
    const auto ctp_simulation = ctp_gate.enqueue_simulation(simulation_auth());
    CHECK(ctp_simulation.reason == JournaledGateReason::WrongEnvironment);
    CHECK(ctp_simulation.error != Error::None);

    auto production_gate = JournaledDispatchGate(gate_config());
    const auto production = production_gate.enqueue_production(gate_auth());
    CHECK(production.error == Error::Blocked);
    CHECK(production.reason == JournaledGateReason::ProductionCertificateUnavailable);
    CHECK(!production.permit.has_value());

    auto wrong_profile = simulation_auth();
    wrong_profile.simulation_profile = "other.profile";
    permit = gate.enqueue_simulation(wrong_profile);
    CHECK(permit.error != Error::None);
    auto claimed_trust = simulation_auth();
    claimed_trust.production_trust = true;
    CHECK(gate.enqueue_simulation(claimed_trust).error != Error::None);
    auto not_simulation = simulation_auth();
    not_simulation.simulation_only = false;
    CHECK(gate.enqueue_simulation(not_simulation).error != Error::None);
}

TEST_CASE(R4_localsim_full_order_fill_position_and_replay) {
    TestDir temp;
    auto cfg = runtime_config();
    LocalSimJournaledRuntime runtime(std::move(cfg));
    CHECK(runtime.start(temp.journal()) == Error::None);
    CHECK(runtime.reference_mark(4000, 1000).error == CoordinatorError::None);

    auto buy = buy_order(2, 4000);
    const auto submitted = runtime.submit_order(buy, 2000);
    CHECK(submitted.error == Error::None);
    CHECK(submitted.called);
    CHECK(!submitted.unknown);
    CHECK(submitted.order.has_value());
    CHECK(submitted.permit.has_value());
    CHECK(runtime.gate_snapshot().returned == 1);
    CHECK(submitted.venue_reply.reports.size() == 1);

    const auto partial = runtime.execute_fill(*submitted.order, "trade-1", 1, 4000, 3000);
    CHECK(partial.error == Error::None);
    CHECK(!partial.reports.empty());
    const auto filled = runtime.execute_fill(*submitted.order, "trade-2", 1, 4000, 4000);
    CHECK(filled.error == Error::None);
    const auto duplicate_fill = runtime.execute_fill(*submitted.order, "trade-2", 1, 4000, 4500);
    CHECK(duplicate_fill.error == Error::Duplicate);
    const auto query = runtime.query(QueryId{1, 1});
    CHECK(query.error == Error::None);
    CHECK(query.snapshot.has_value());
    CHECK(query.snapshot->positions[0] == 2);
    CHECK(query.snapshot->orders.size() == 1);
    CHECK(query.snapshot->orders.front().status == SimOrderStatus::Filled);

    auto sell = buy_order(1, 4000);
    sell.intent.side = Side::Sell;
    sell.client_id = ClientOrderId{"cli", "c2"};
    const auto sell_submitted = runtime.submit_order(sell, 5000);
    CHECK(sell_submitted.error == Error::None);
    CHECK(sell_submitted.order.has_value());
    const auto cancel = runtime.cancel(*sell_submitted.order, CancelActionId{7, 1}, 6000);
    CHECK(cancel.error == Error::None);
    const auto cancel_query = runtime.query(QueryId{1, 2});
    CHECK(cancel_query.snapshot.has_value());
    CHECK(cancel_query.snapshot->orders.back().status == SimOrderStatus::Canceled);
    LocalSimVenue cancel_failure_venue(sim_peer(sim_core()));
    const auto first_seen = cancel_failure_venue.receive(SimOrderRequest{
        OrderId{7, 9}, buy_order(1, 4000).intent, sim_core().strategy, std::nullopt});
    CHECK(first_seen.error == Error::None);
    CHECK(cancel_failure_venue.cancel(OrderId{7, 9}, CancelActionId{7, 1}).error == Error::None);
    const auto cancel_again = cancel_failure_venue.cancel(OrderId{7, 9}, CancelActionId{7, 2});
    CHECK(cancel_again.error == Error::None);
    CHECK(!cancel_again.reports.empty());
    const auto* reject_report = std::get_if<CancelReport>(&cancel_again.reports.front());
    CHECK(reject_report != nullptr);
    CHECK(reject_report->state == CancelState::Rejected);

    CHECK(runtime.shutdown() == Error::None);

    ReplayOptions options;
    options.expected_identity = JournalIdentity{JournalId{"p03.journal.7"}, WriterEpoch{1}};
    options.expected_config = runtime_config().core;
    options.expected_run_id = 1;
    const auto replay = replay_journal_file(temp.journal(), options);
    CHECK(replay.status == ReplayStatus::Complete);
    CHECK(replay.state_view != nullptr);
    CHECK(replay.state_view->state().orders.size() == 2);
    CHECK(replay.state_view->state().positions.booked()[0] == 2);
    CHECK(replay.state_view->state().executions.records().size() == 2);
}

TEST_CASE(R4_localsim_risk_rejection_and_kill_block) {
    TestDir temp;
    auto cfg = runtime_config();
    LocalSimJournaledRuntime runtime(std::move(cfg));
    CHECK(runtime.start(temp.journal()) == Error::None);
    CHECK(runtime.reference_mark(4000, 1000).error == CoordinatorError::None);

    auto rejected = buy_order(1, 5000);
    const auto rejected_result = runtime.submit_order(rejected, 2000);
    CHECK(rejected_result.error != Error::None);
    CHECK(!rejected_result.called);
    CHECK(!rejected_result.permit.has_value());
    CHECK(runtime.gate_snapshot().total == 0);

    const auto normal = runtime.submit_order(buy_order(1, 4000), 3000);
    CHECK(normal.error == Error::None);
    CHECK(normal.called);
    CHECK(runtime.gate_snapshot().returned == 1);

    const auto killed = runtime.kill(4000);
    CHECK(killed.error == CoordinatorError::None);
    CHECK(runtime.gate_snapshot().kill_active);
    CHECK(!runtime.gate_snapshot().open);
    auto after_kill = buy_order(1, 4000);
    after_kill.client_id = ClientOrderId{"cli", "after-kill"};
    const auto blocked = runtime.submit_order(after_kill, 5000);
    CHECK(blocked.error != Error::None);
    CHECK(!blocked.called);
    CHECK(!blocked.permit.has_value());
    CHECK(runtime.gate_snapshot().total == 1);
}






namespace {

std::wstring quote(const std::filesystem::path& path) {
    std::wstring value = path.wstring();
    std::wstring quoted = L"\"";
    for (const wchar_t ch : value) {
        if (ch == L'"') quoted += L'\\';
        quoted += ch;
    }
    quoted += L"\"";
    return quoted;
}

std::filesystem::path executable_dir() {
    std::wstring buffer(32768, L'\0');
    const DWORD length = GetModuleFileNameW(nullptr, buffer.data(),
                                            static_cast<DWORD>(buffer.size()));
    buffer.resize(length);
    return std::filesystem::path(buffer).parent_path();
}

} // namespace

TEST_CASE(R4_localsim_process_crash_then_replay_prefix) {
    TestDir temp;
    const auto probe = executable_dir() / L"p03_r4_localsim_probe.exe";
    CHECK(std::filesystem::exists(probe));
    const auto journal = temp.journal();
    const auto phase = temp.root / "phase.txt";
    const std::wstring command = quote(probe) + L" --journal " + quote(journal) +
        L" --phase " + quote(phase);
    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    PROCESS_INFORMATION process{};
    std::wstring mutable_command = command;
    const BOOL started = CreateProcessW(probe.c_str(), mutable_command.data(), nullptr, nullptr,
                                        FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &startup,
                                        &process);
    CHECK(started != FALSE);
    if (!started) return;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(15);
    bool ready = false;
    while (std::chrono::steady_clock::now() < deadline) {
        if (WaitForSingleObject(process.hProcess, 0) == WAIT_OBJECT_0) break;
        std::ifstream input(phase, std::ios::binary);
        std::string text;
        std::getline(input, text);
        if (text == "ready") {
            ready = true;
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    CHECK(ready);
    if (!ready) {
        TerminateProcess(process.hProcess, 0xC3E0);
        WaitForSingleObject(process.hProcess, 5000);
        CloseHandle(process.hThread);
        CloseHandle(process.hProcess);
        return;
    }
    CHECK(TerminateProcess(process.hProcess, 0xC3E0) != FALSE);
    WaitForSingleObject(process.hProcess, 5000);
    DWORD exit_code{};
    GetExitCodeProcess(process.hProcess, &exit_code);
    CloseHandle(process.hThread);
    CloseHandle(process.hProcess);
    CHECK_EQ(exit_code, DWORD{0xC3E0});

    std::ifstream before_input(journal, std::ios::binary);
    const std::vector<char> before((std::istreambuf_iterator<char>(before_input)),
                                   std::istreambuf_iterator<char>());
    before_input.close();
    ReplayOptions options;
    options.expected_identity = JournalIdentity{JournalId{"p03.journal.7"}, WriterEpoch{1}};
    options.expected_config = sim_core();
    options.expected_run_id = 1;
    const auto replay = replay_journal_file(journal, options);
    CHECK(replay.status == ReplayStatus::Complete);
    CHECK(replay.state_view != nullptr);
    if (replay.state_view) {
        CHECK(replay.state_view->state().orders.size() == 1);
        CHECK(replay.state_view->state().executions.records().size() == 1);
        CHECK(replay.state_view->state().positions.booked()[0] == 1);
    }
    std::ifstream after_input(journal, std::ios::binary);
    const std::vector<char> after((std::istreambuf_iterator<char>(after_input)),
                                  std::istreambuf_iterator<char>());
    CHECK(before == after);
}

