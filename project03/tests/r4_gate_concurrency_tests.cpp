#include "test.hpp"
#include "p03/journaled_dispatch_gate.hpp"
#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <exception>
#include <functional>
#include <mutex>
#include <stdexcept>
#include <thread>
#include <utility>
#include <vector>

using namespace p03;

namespace {

constexpr std::uint64_t test_instance = 7;
constexpr int test_day_ymd = 20261206;

struct StartBarrier {
    explicit StartBarrier(std::size_t count) : remaining(count) {}
    void wait() {
        std::unique_lock lock(mutex);
        if (--remaining == 0) cv.notify_all();
        else cv.wait(lock, [this] { return remaining == 0; });
    }
    std::mutex mutex;
    std::condition_variable cv;
    std::size_t remaining;
};

[[noreturn]] void fail(const char* message) {
    throw std::runtime_error(message);
}

void ensure(bool condition, const char* message) {
    if (!condition) fail(message);
}

void run_concurrent(std::vector<std::function<void()>> tasks) {
    StartBarrier barrier(tasks.size());
    std::vector<std::exception_ptr> errors(tasks.size());
    std::vector<std::thread> threads;
    threads.reserve(tasks.size());
    for (std::size_t index = 0; index < tasks.size(); ++index) {
        threads.emplace_back([&, index] {
            barrier.wait();
            try {
                tasks[index]();
            } catch (...) {
                errors[index] = std::current_exception();
            }
        });
    }
    for (auto& thread : threads) thread.join();
    for (const auto& error : errors) {
        if (error) std::rethrow_exception(error);
    }
}

RunId test_run() { return RunId{"localsim-run"}; }

BusinessScope test_scope() {
    return BusinessScope{"acct", InstrumentKey{"SHFE", "rb2701"},
                         TradingDay{test_day_ymd}, 1};
}

JournalIdentity test_journal() {
    return JournalIdentity{JournalId{"p03.journal.7"}, WriterEpoch{1}};
}

r3::CertificateEvidenceFence test_fence() {
    r3::CertificateEvidenceFence fence;
    fence.journal = test_journal();
    fence.run = test_run();
    fence.account = r3b0::ExternalAccountIdentity{"acct", "LOCAL", "LocalSim"};
    fence.day = TradingDay{test_day_ymd};
    fence.contracts = {InstrumentKey{"SHFE", "rb2701"}};
    fence.recovery_epoch = RecoveryEpoch{1};
    fence.loss_generation = LossGeneration{};
    fence.latch_version = GateLatchVersion{1};
    fence.last_event_seq = 0;
    fence.last_core_sequence = 0;
    fence.last_ingress_sequence = 0;
    fence.coverage_version = 1;
    fence.observation_version = 1;
    fence.profile_version = std::string(local_sim_dispatch_profile);
    fence.source_session = SourceSessionIdentity{
        std::string(local_sim_dispatch_profile), "localsim.session.1", 1};
    fence.valid_until = 0;
    return fence;
}

JournaledGateConfig test_gate_config(std::size_t capacity = 64,
                                     DispatchEndpointKind endpoint =
                                         DispatchEndpointKind::LocalSimulation) {
    JournaledGateConfig config;
    config.instance = test_instance;
    config.run = test_run();
    config.scope = test_scope();
    config.strategy = StrategyId{"fixture.default.strategy"};
    config.dispatch_epoch = DispatchEpoch{1};
    config.endpoint = endpoint;
    config.simulation_profile = std::string(local_sim_dispatch_profile);
    config.simulation_session = "localsim.session.1";
    config.journal_identity = test_journal();
    config.capacity = capacity;
    return config;
}

JournaledGateJournalEvidence test_journal_evidence(std::uint64_t ack = 10,
                                                   std::uint64_t durable = 10,
                                                   std::uint64_t decision = 10) {
    JournaledGateJournalEvidence evidence;
    evidence.identity = test_journal();
    evidence.worker_state = JournalWorkerState::Running;
    evidence.faulted = false;
    evidence.snapshot_version = 1;
    evidence.acknowledged_sequence = ack;
    evidence.durable_sequence = durable;
    evidence.last_decision_boundary = JournalBatchBoundary{
        test_journal(), JournalBatchNumber{1}, JournalSequence{1},
        JournalSequence{decision}, JournalSequence{0}};
    return evidence;
}

JournaledGateRecoveryEvidence test_recovery_evidence() {
    JournaledGateRecoveryEvidence evidence;
    evidence.recovery_epoch = RecoveryEpoch{1};
    evidence.loss_generation = LossGeneration{};
    evidence.latch_version = GateLatchVersion{1};
    evidence.kill_active = false;
    evidence.production_certificate_valid = false;
    evidence.fence = test_fence();
    return evidence;
}

DispatchAuthorizationFact test_auth(std::uint64_t seq = 1,
                                    LogicalTime expires = 1000) {
    DispatchAuthorizationFact fact;
    fact.authorization = DispatchAuthorizationId{test_instance, seq};
    fact.command = CommandId{test_instance, seq};
    fact.order = OrderId{test_instance, seq};
    fact.reservation = ReservationId{test_instance, seq + 1};
    fact.run = test_run();
    fact.scope = test_scope();
    fact.dispatch_epoch = DispatchEpoch{1};
    fact.required_prefix = RequiredJournalPrefix{test_journal(), JournalSequence{10}};
    fact.expires_at = expires;
    fact.strategy = StrategyId{"fixture.default.strategy"};
    return fact;
}

SimulationDispatchAuthorization test_simulation_auth(std::uint64_t seq = 1,
                                                     LogicalTime expires = 1000) {
    SimulationDispatchAuthorization simulation;
    simulation.authorization = test_auth(seq, expires);
    simulation.simulation_profile = std::string(local_sim_dispatch_profile);
    simulation.simulation_session = "localsim.session.1";
    simulation.recovery_epoch = RecoveryEpoch{1};
    simulation.loss_generation = LossGeneration{};
    simulation.latch_version = GateLatchVersion{1};
    simulation.evidence_fence = test_fence();
    simulation.simulation_only = true;
    simulation.production_trust = false;
    return simulation;
}

void rejection_probe(JournaledDispatchGate& gate,
                     const std::function<JournaledGateDecision()>& invoke,
                     Error expected_error, JournaledGateReason expected_reason,
                     bool expected_open, std::size_t iterations) {
    run_concurrent({
        [&] {
            for (std::size_t index = 0; index < iterations; ++index) {
                const auto decision = invoke();
                if (decision.error != expected_error ||
                    decision.reason != expected_reason || decision.permit.has_value()) {
                    fail("unexpected rejection decision");
                }
            }
        },
        [&] {
            for (std::size_t index = 0; index < iterations; ++index) {
                const auto reason = gate.last_reason();
                (void)reason;
            }
        },
        [&] {
            for (std::size_t index = 0; index < iterations; ++index) {
                const auto snapshot = gate.snapshot();
                if (snapshot.open != expected_open || snapshot.kill_active ||
                    snapshot.total != 0) {
                    fail("rejection path changed gate state");
                }
            }
        },
    });
}

} // namespace

TEST_CASE(R4_GATE_concurrency_production_reject_and_reason_read) {
    JournaledDispatchGate gate(test_gate_config(64, DispatchEndpointKind::CtpProduction));
    CHECK(!gate.snapshot().open);
    const auto auth = test_auth();
    constexpr std::size_t iterations = 10000;
    run_concurrent({
        [&] {
            for (std::size_t index = 0; index < iterations; ++index) {
                const auto decision = gate.enqueue_production(auth);
                if (decision.error != Error::Blocked ||
                    decision.reason !=
                        JournaledGateReason::ProductionCertificateUnavailable ||
                    decision.permit.has_value()) {
                    fail("production path was not fail-closed");
                }
            }
        },
        [&] {
            for (std::size_t index = 0; index < iterations; ++index) {
                const auto reason = gate.last_reason();
                (void)reason;
            }
        },
        [&] {
            for (std::size_t index = 0; index < iterations; ++index) {
                const auto snapshot = gate.snapshot();
                if (snapshot.open || snapshot.kill_active || snapshot.total != 0) {
                    fail("production rejection changed gate state");
                }
            }
        },
    });
    const auto snapshot = gate.snapshot();
    CHECK(!snapshot.open);
    CHECK(!snapshot.kill_active);
    CHECK_EQ(snapshot.total, std::size_t{0});
    CHECK(gate.last_reason() ==
          JournaledGateReason::ProductionCertificateUnavailable);
}

TEST_CASE(R4_GATE_concurrency_simulation_precheck_rejections) {
    constexpr std::size_t iterations = 4000;
    {
        JournaledDispatchGate gate(test_gate_config(64, DispatchEndpointKind::CtpProduction));
        const auto simulation = test_simulation_auth();
        rejection_probe(gate, [&] { return gate.enqueue_simulation(simulation); },
                        Error::Blocked, JournaledGateReason::WrongEnvironment,
                        false, iterations);
    }
    JournaledDispatchGate local(test_gate_config());
    CHECK(local.update_evidence(test_journal_evidence(), test_recovery_evidence()) ==
          Error::None);
    auto wrong_profile = test_simulation_auth();
    wrong_profile.simulation_profile = "other.profile";
    rejection_probe(local, [&] { return local.enqueue_simulation(wrong_profile); },
                    Error::Blocked, JournaledGateReason::WrongEnvironment, true,
                    iterations);
    auto wrong_session = test_simulation_auth();
    wrong_session.simulation_session = "other.session";
    rejection_probe(local, [&] { return local.enqueue_simulation(wrong_session); },
                    Error::Blocked, JournaledGateReason::WrongEnvironment, true,
                    iterations);
    auto bad_schema = test_simulation_auth();
    bad_schema.schema_version = 2;
    rejection_probe(local, [&] { return local.enqueue_simulation(bad_schema); },
                    Error::InvalidInput, JournaledGateReason::InvalidInput, true,
                    iterations);
    auto empty_profile = test_simulation_auth();
    empty_profile.simulation_profile.clear();
    rejection_probe(local, [&] { return local.enqueue_simulation(empty_profile); },
                    Error::InvalidInput, JournaledGateReason::InvalidInput, true,
                    iterations);
    auto production_trust = test_simulation_auth();
    production_trust.production_trust = true;
    rejection_probe(local,
                    [&] { return local.enqueue_simulation(production_trust); },
                    Error::InvalidInput, JournaledGateReason::InvalidInput, true,
                    iterations);
    auto not_simulation = test_simulation_auth();
    not_simulation.simulation_only = false;
    rejection_probe(local, [&] { return local.enqueue_simulation(not_simulation); },
                    Error::InvalidInput, JournaledGateReason::InvalidInput, true,
                    iterations);
    auto bad_fact = test_simulation_auth();
    bad_fact.authorization.expires_at = 0;
    rejection_probe(local, [&] { return local.enqueue_simulation(bad_fact); },
                    Error::InvalidInput, JournaledGateReason::InvalidInput, true,
                    iterations);
    const auto snapshot = local.snapshot();
    CHECK(snapshot.open);
    CHECK(!snapshot.kill_active);
    CHECK_EQ(snapshot.total, std::size_t{0});
}

TEST_CASE(R4_GATE_concurrency_kill_enqueue_and_evidence_updates) {
    constexpr std::size_t iterations = 8000;
    {
        JournaledDispatchGate gate(test_gate_config());
        CHECK(gate.update_evidence(test_journal_evidence(), test_recovery_evidence()) ==
              Error::None);
        const auto auth = test_auth();
        run_concurrent({
            [&] {
                for (std::size_t index = 0; index < iterations; ++index) {
                    const auto decision = gate.enqueue_production(auth);
                    if (decision.error != Error::Blocked ||
                        decision.reason !=
                            JournaledGateReason::ProductionCertificateUnavailable ||
                        decision.permit.has_value()) {
                        fail("production rejection changed under concurrent kill");
                    }
                }
            },
            [&] {
                gate.kill();
                for (std::size_t index = 0; index < 500; ++index) {
                    const auto snapshot = gate.snapshot();
                    if (!snapshot.kill_active || snapshot.open) {
                        fail("kill state not visible");
                    }
                }
            },
            [&] {
                for (std::size_t index = 0; index < iterations; ++index) {
                    const auto reason = gate.last_reason();
                    (void)reason;
                }
            },
        });
        const auto snapshot = gate.snapshot();
        CHECK(snapshot.kill_active);
        CHECK(!snapshot.open);
        CHECK_EQ(snapshot.total, std::size_t{0});
    }
    {
        JournaledDispatchGate gate(test_gate_config());
        CHECK(gate.update_evidence(test_journal_evidence(), test_recovery_evidence()) ==
              Error::None);
        std::vector<DispatchPermitId> granted;
        for (std::uint64_t seq = 1; seq <= 8; ++seq) {
            const auto decision = gate.enqueue_simulation(test_simulation_auth(seq));
            CHECK(decision.error == Error::None);
            CHECK(decision.permit.has_value());
            if (decision.permit) granted.push_back(*decision.permit);
        }
        run_concurrent({
            [&] {
                for (std::uint64_t seq = 9; seq <= 64; ++seq) {
                    const auto decision =
                        gate.enqueue_simulation(test_simulation_auth(seq));
                    if (decision.permit) {
                        granted.push_back(*decision.permit);
                    } else if (decision.error != Error::Halted ||
                               decision.reason != JournaledGateReason::KillActive) {
                        fail("unexpected enqueue outcome during concurrent kill");
                    }
                }
            },
            [&] { gate.kill(); },
        });
        const auto snapshot = gate.snapshot();
        CHECK(snapshot.kill_active);
        CHECK(!snapshot.open);
        CHECK_EQ(snapshot.total, granted.size());
        CHECK_EQ(snapshot.aborted, granted.size());
        CHECK_EQ(snapshot.queued, std::size_t{0});
        CHECK_EQ(snapshot.claimed, std::size_t{0});
        CHECK_EQ(snapshot.committed, std::size_t{0});
        for (const auto permit : granted) {
            const auto state = gate.permit(permit);
            CHECK(state.has_value());
            if (state) {
                CHECK(state->state == DispatchPermitState::AbortedBeforeCall);
                CHECK(!state->unknown_after_commit);
            }
        }
    }
    {
        JournaledDispatchGate gate(test_gate_config());
        CHECK(gate.update_evidence(test_journal_evidence(), test_recovery_evidence()) ==
              Error::None);
        auto wrong_profile = test_simulation_auth();
        wrong_profile.simulation_profile = "other.profile";
        run_concurrent({
            [&] {
                for (std::size_t index = 0; index < iterations; ++index) {
                    const auto decision = gate.enqueue_simulation(wrong_profile);
                    if (decision.error != Error::Blocked ||
                        decision.reason != JournaledGateReason::WrongEnvironment ||
                        decision.permit.has_value()) {
                        fail("precheck rejection changed under concurrent evidence update");
                    }
                }
            },
            [&] {
                for (std::size_t index = 0; index < 1000; ++index) {
                    if (gate.update_evidence(test_journal_evidence(),
                                             test_recovery_evidence()) != Error::None) {
                        fail("valid evidence update failed");
                    }
                }
            },
            [&] {
                for (std::size_t index = 0; index < iterations; ++index) {
                    const auto reason = gate.last_reason();
                    (void)reason;
                }
            },
        });
        CHECK(gate.snapshot().open);
        CHECK_EQ(gate.snapshot().total, std::size_t{0});
    }
    {
        JournaledDispatchGate gate(test_gate_config());
        auto bad_journal = test_journal_evidence();
        bad_journal.identity = JournalIdentity{JournalId{"p03.journal.other"},
                                               WriterEpoch{1}};
        auto bad_input = test_simulation_auth();
        bad_input.schema_version = 2;
        run_concurrent({
            [&] {
                for (std::size_t index = 0; index < iterations; ++index) {
                    const auto decision = gate.enqueue_simulation(bad_input);
                    if (decision.error != Error::InvalidInput ||
                        decision.reason != JournaledGateReason::InvalidInput ||
                        decision.permit.has_value()) {
                        fail("invalid input rejection changed under evidence fault");
                    }
                }
            },
            [&] {
                for (std::size_t index = 0; index < 1000; ++index) {
                    if (gate.update_evidence(bad_journal, test_recovery_evidence()) !=
                        Error::WrongIdentity) {
                        fail("wrong journal identity was not rejected");
                    }
                }
            },
            [&] {
                for (std::size_t index = 0; index < iterations; ++index) {
                    const auto reason = gate.last_reason();
                    (void)reason;
                }
            },
        });
        const auto snapshot = gate.snapshot();
        CHECK(!snapshot.open);
        CHECK(snapshot.journal_faulted);
        CHECK_EQ(snapshot.total, std::size_t{0});
    }
}

TEST_CASE(R4_GATE_concurrency_claim_commit_and_permit_queries) {
    constexpr std::size_t iterations = 6000;
    {
        JournaledDispatchGate gate(test_gate_config());
        CHECK(gate.update_evidence(test_journal_evidence(), test_recovery_evidence()) ==
              Error::None);
        const auto first = gate.enqueue_simulation(test_simulation_auth(1));
        const auto second = gate.enqueue_simulation(test_simulation_auth(2));
        CHECK(first.error == Error::None);
        CHECK(second.error == Error::None);
        CHECK(first.permit.has_value());
        CHECK(second.permit.has_value());
        const auto p1 = *first.permit;
        auto bad_input = test_simulation_auth();
        bad_input.schema_version = 2;
        auto wrong_profile = test_simulation_auth();
        wrong_profile.simulation_profile = "other.profile";
        run_concurrent({
            [&] {
                for (std::size_t index = 0; index < iterations; ++index) {
                    const auto& auth = (index % 2 == 0) ? bad_input : wrong_profile;
                    const auto decision = gate.enqueue_simulation(auth);
                    if (decision.permit.has_value()) fail("rejection created a permit");
                    if (index % 2 == 0) {
                        if (decision.error != Error::InvalidInput ||
                            decision.reason != JournaledGateReason::InvalidInput) {
                            fail("invalid input changed under concurrent claim/commit");
                        }
                    } else if (decision.error != Error::Blocked ||
                               decision.reason !=
                                   JournaledGateReason::WrongEnvironment) {
                        fail("wrong environment changed under concurrent claim/commit");
                    }
                }
            },
            [&] {
                if (gate.claim(p1, 100) != Error::None) fail("claim failed");
                for (std::size_t index = 0; index < 2000; ++index) {
                    std::this_thread::yield();
                }
                if (gate.try_commit_call(p1, 100) != Error::None) {
                    fail("commit failed");
                }
                for (std::size_t index = 0; index < 2000; ++index) {
                    std::this_thread::yield();
                }
                if (gate.call_returned(p1) != Error::None) fail("return failed");
            },
            [&] {
                bool seen = false;
                std::uint64_t previous_rank = 0;
                for (std::size_t index = 0; index < iterations; ++index) {
                    const auto reason = gate.last_reason();
                    (void)reason;
                    const auto snapshot = gate.snapshot();
                    if (snapshot.queued + snapshot.claimed + snapshot.committed +
                            snapshot.returned + snapshot.aborted != snapshot.total ||
                        snapshot.total != 2 || snapshot.kill_active ||
                        snapshot.journal_faulted) {
                        fail("inconsistent gate snapshot during claim/commit");
                    }
                    const auto permit = gate.permit(p1);
                    if (permit) {
                        if (permit->permit != p1 ||
                            permit->authorization.command.serial != 1 ||
                            !permit->simulation) {
                            fail("permit snapshot identity mismatch");
                        }
                        std::uint64_t rank = 0;
                        switch (permit->state) {
                        case DispatchPermitState::Queued: rank = 1; break;
                        case DispatchPermitState::Claimed: rank = 2; break;
                        case DispatchPermitState::CallCommitted: rank = 3; break;
                        case DispatchPermitState::CallReturned: rank = 4; break;
                        case DispatchPermitState::AbortedBeforeCall: rank = 5; break;
                        }
                        if (seen && rank < previous_rank) {
                            fail("permit state moved backwards");
                        }
                        seen = true;
                        previous_rank = rank;
                    }
                }
            },
        });
        const auto snapshot = gate.snapshot();
        CHECK_EQ(snapshot.total, std::size_t{2});
        CHECK_EQ(snapshot.queued, std::size_t{1});
        CHECK_EQ(snapshot.returned, std::size_t{1});
        const auto state = gate.permit(p1);
        CHECK(state.has_value());
        CHECK(state->state == DispatchPermitState::CallReturned);
    }
    for (std::size_t iteration = 0; iteration < 96; ++iteration) {
        JournaledDispatchGate gate(test_gate_config());
        CHECK(gate.update_evidence(test_journal_evidence(), test_recovery_evidence()) ==
              Error::None);
        const auto enqueued = gate.enqueue_simulation(test_simulation_auth());
        CHECK(enqueued.error == Error::None);
        CHECK(enqueued.permit.has_value());
        if (!enqueued.permit) continue;
        const auto permit = *enqueued.permit;
        Error claim_error = Error::None;
        run_concurrent({
            [&] { claim_error = gate.claim(permit, 100); },
            [&] { gate.kill(); },
        });
        const auto state = gate.permit(permit);
        CHECK(state.has_value());
        CHECK(state->state == DispatchPermitState::AbortedBeforeCall);
        CHECK(claim_error == Error::None || claim_error == Error::Halted);
        CHECK(gate.try_commit_call(permit, 100) == Error::Blocked);
        CHECK(gate.snapshot().kill_active);
        CHECK(!gate.snapshot().open);
        CHECK_EQ(gate.snapshot().aborted, std::size_t{1});
    }
    for (std::size_t iteration = 0; iteration < 96; ++iteration) {
        JournaledDispatchGate gate(test_gate_config());
        CHECK(gate.update_evidence(test_journal_evidence(), test_recovery_evidence()) ==
              Error::None);
        const auto enqueued = gate.enqueue_simulation(test_simulation_auth());
        CHECK(enqueued.error == Error::None);
        CHECK(enqueued.permit.has_value());
        if (!enqueued.permit) continue;
        const auto permit = *enqueued.permit;
        CHECK(gate.claim(permit, 100) == Error::None);
        Error commit_error = Error::None;
        run_concurrent({
            [&] { commit_error = gate.try_commit_call(permit, 100); },
            [&] { gate.kill(); },
        });
        const auto state = gate.permit(permit);
        CHECK(state.has_value());
        const auto snapshot = gate.snapshot();
        CHECK(snapshot.kill_active);
        CHECK(!snapshot.open);
        if (commit_error == Error::None) {
            CHECK(state->state == DispatchPermitState::CallCommitted);
            CHECK(state->unknown_after_commit);
            CHECK_EQ(snapshot.committed, std::size_t{1});
            CHECK_EQ(snapshot.unknown, std::size_t{1});
            CHECK_EQ(snapshot.aborted, std::size_t{0});
        } else {
            CHECK(commit_error == Error::Blocked);
            CHECK(state->state == DispatchPermitState::AbortedBeforeCall);
            CHECK(!state->unknown_after_commit);
            CHECK_EQ(snapshot.aborted, std::size_t{1});
            CHECK_EQ(snapshot.committed, std::size_t{0});
        }
    }
}

TEST_CASE(R4_GATE_concurrency_snapshot_consistency_and_mixed_flow) {
    constexpr std::size_t permit_count = 32;
    JournaledDispatchGate gate(test_gate_config(64));
    CHECK(gate.update_evidence(test_journal_evidence(), test_recovery_evidence()) ==
          Error::None);
    std::vector<SimulationDispatchAuthorization> auths;
    auths.reserve(permit_count);
    for (std::uint64_t seq = 1; seq <= permit_count; ++seq) {
        auths.push_back(test_simulation_auth(seq));
    }
    std::array<std::atomic<std::uint64_t>, permit_count> serials{};
    for (auto& serial : serials) serial.store(0);
    std::atomic<std::size_t> published{0};
    std::atomic<std::size_t> completed_stages{0};
    std::atomic<std::size_t> query_rounds{0};
    const auto journal = test_journal_evidence();
    const auto recovery = test_recovery_evidence();
    struct StageCounter {
        std::atomic<std::size_t>& counter;
        ~StageCounter() { counter.fetch_add(1); }
    };
    run_concurrent({
        [&] {
            StageCounter stage{completed_stages};
            for (std::size_t index = 0; index < permit_count; ++index) {
                const auto decision = gate.enqueue_simulation(auths[index]);
                if (decision.error != Error::None || !decision.permit ||
                    decision.permit->serial != index + 1 ||
                    decision.reason != JournaledGateReason::None) {
                    fail("valid enqueue failed in mixed flow");
                }
                serials[index].store(decision.permit->serial,
                                     std::memory_order_release);
                published.store(index + 1, std::memory_order_release);
            }
        },
        [&] {
            StageCounter stage{completed_stages};
            for (std::size_t index = 0; index < permit_count; ++index) {
                const auto deadline =
                    std::chrono::steady_clock::now() + std::chrono::seconds(10);
                while (published.load(std::memory_order_acquire) < index + 1) {
                    if (std::chrono::steady_clock::now() >= deadline) {
                        fail("timed out waiting for enqueued permit");
                    }
                    std::this_thread::yield();
                }
                const DispatchPermitId permit{
                    test_instance,
                    serials[index].load(std::memory_order_acquire)};
                if (gate.claim(permit, 100) != Error::None) fail("claim failed");
                if (gate.try_commit_call(permit, 100) != Error::None) {
                    fail("commit failed");
                }
                if (gate.call_returned(permit) != Error::None) {
                    fail("call_returned failed");
                }
            }
        },
        [&] {
            StageCounter stage{completed_stages};
            for (std::size_t index = 0; index < 1000; ++index) {
                if (gate.update_evidence(journal, recovery) != Error::None) {
                    fail("evidence update failed in mixed flow");
                }
            }
        },
        [&] {
            const auto deadline =
                std::chrono::steady_clock::now() + std::chrono::seconds(15);
            do {
                const auto snapshot = gate.snapshot();
                if (snapshot.queued + snapshot.claimed + snapshot.committed +
                            snapshot.returned + snapshot.aborted != snapshot.total ||
                    snapshot.total > permit_count ||
                    snapshot.epoch.value != 1 || snapshot.kill_active ||
                    snapshot.journal_faulted || !snapshot.open) {
                    fail("inconsistent snapshot in mixed flow");
                }
                const auto reason = gate.last_reason();
                if (static_cast<std::uint32_t>(reason) >
                    static_cast<std::uint32_t>(JournaledGateReason::UnknownSend)) {
                    fail("invalid diagnostic reason in mixed flow");
                }
                query_rounds.fetch_add(1, std::memory_order_relaxed);
                if (std::chrono::steady_clock::now() >= deadline) {
                    fail("snapshot query timed out in mixed flow");
                }
                std::this_thread::yield();
            } while (completed_stages.load(std::memory_order_acquire) < 3);
        },
    });
    const auto snapshot = gate.snapshot();
    CHECK_EQ(snapshot.total, permit_count);
    CHECK_EQ(snapshot.returned, permit_count);
    CHECK_EQ(snapshot.queued, std::size_t{0});
    CHECK_EQ(snapshot.claimed, std::size_t{0});
    CHECK_EQ(snapshot.committed, std::size_t{0});
    CHECK_EQ(snapshot.aborted, std::size_t{0});
    CHECK(snapshot.open);
    CHECK(!snapshot.kill_active);
    CHECK(query_rounds.load() > 0);
}

TEST_CASE(R4_GATE_boundary_capacity_duplicate_unknown_and_valid_flow) {
    {
        JournaledDispatchGate production(
            test_gate_config(8, DispatchEndpointKind::CtpProduction));
        auto recovery = test_recovery_evidence();
        recovery.production_certificate_valid = true;
        CHECK(production.update_evidence(test_journal_evidence(), recovery) ==
              Error::None);
        CHECK(!production.snapshot().open);
        const auto production_decision = production.enqueue_production(test_auth());
        CHECK(production_decision.error == Error::Blocked);
        CHECK(production_decision.reason ==
              JournaledGateReason::ProductionCertificateUnavailable);
        CHECK(!production_decision.permit.has_value());
        const auto simulation_decision =
            production.enqueue_simulation(test_simulation_auth());
        CHECK(simulation_decision.error == Error::Blocked);
        CHECK(simulation_decision.reason == JournaledGateReason::WrongEnvironment);
        CHECK(!simulation_decision.permit.has_value());
        CHECK_EQ(production.snapshot().total, std::size_t{0});
    }
    {
        JournaledDispatchGate gate(test_gate_config(2));
        CHECK(gate.update_evidence(test_journal_evidence(), test_recovery_evidence()) ==
              Error::None);
        const auto first = gate.enqueue_simulation(test_simulation_auth(1));
        CHECK(first.error == Error::None);
        CHECK(first.reason == JournaledGateReason::None);
        CHECK(first.permit.has_value());
        const auto duplicate = gate.enqueue_simulation(test_simulation_auth(1));
        CHECK(duplicate.error == Error::Duplicate);
        CHECK(duplicate.reason == JournaledGateReason::Duplicate);
        CHECK(!duplicate.permit.has_value());
        CHECK_EQ(gate.snapshot().total, std::size_t{1});
        const auto second = gate.enqueue_simulation(test_simulation_auth(2));
        CHECK(second.error == Error::None);
        CHECK(second.permit.has_value());
        const auto full = gate.enqueue_simulation(test_simulation_auth(3));
        CHECK(full.error == Error::Capacity);
        CHECK(full.reason == JournaledGateReason::Capacity);
        CHECK(!full.permit.has_value());
        CHECK_EQ(gate.snapshot().total, std::size_t{2});
        CHECK_EQ(gate.snapshot().queued, std::size_t{2});

        const auto p1 = *first.permit;
        const auto p2 = *second.permit;
        CHECK(gate.claim(p1, 100) == Error::None);
        CHECK(gate.claim(p1, 100) == Error::Duplicate);
        CHECK(gate.try_commit_call(p1, 100) == Error::None);
        CHECK(gate.try_commit_call(p1, 100) == Error::Blocked);
        CHECK(gate.call_returned(p1) == Error::None);
        CHECK(gate.call_returned(p1) == Error::Blocked);

        CHECK(gate.claim(p2, 100) == Error::None);
        CHECK(gate.try_commit_call(p2, 100) == Error::None);
        CHECK(gate.mark_call_unknown(p2) == Error::None);
        auto unknown = gate.permit(p2);
        CHECK(unknown.has_value());
        CHECK(unknown->state == DispatchPermitState::CallCommitted);
        CHECK(unknown->unknown_after_commit);
        CHECK_EQ(gate.snapshot().unknown, std::size_t{1});
        CHECK(gate.try_commit_call(p2, 100) == Error::Blocked);
        unknown = gate.permit(p2);
        CHECK(unknown.has_value());
        CHECK(unknown->state == DispatchPermitState::CallCommitted);
        CHECK(unknown->unknown_after_commit);
        CHECK(gate.call_returned(p2, Error::InjectedFailure) == Error::None);
        CHECK(gate.mark_call_unknown(p2) == Error::Blocked);
        const auto returned = gate.permit(p2);
        CHECK(returned.has_value());
        CHECK(returned->state == DispatchPermitState::CallReturned);
        CHECK(returned->call_error == Error::InjectedFailure);
        CHECK(!returned->unknown_after_commit);
        CHECK_EQ(gate.snapshot().unknown, std::size_t{0});
        CHECK_EQ(gate.snapshot().returned, std::size_t{2});
        CHECK_EQ(gate.snapshot().committed, std::size_t{0});
    }
    {
        JournaledDispatchGate gate(test_gate_config());
        CHECK(gate.update_evidence(test_journal_evidence(), test_recovery_evidence()) ==
              Error::None);
        const auto enqueued = gate.enqueue_simulation(test_simulation_auth());
        CHECK(enqueued.error == Error::None);
        CHECK(enqueued.reason == JournaledGateReason::None);
        CHECK(enqueued.permit.has_value());
        const auto permit = *enqueued.permit;
        CHECK(gate.claim(permit, 100) == Error::None);
        CHECK(gate.try_commit_call(permit, 100) == Error::None);
        CHECK(gate.call_returned(permit) == Error::None);
        const auto state = gate.permit(permit);
        CHECK(state.has_value());
        CHECK(state->state == DispatchPermitState::CallReturned);
        CHECK(state->simulation);
        CHECK(!state->unknown_after_commit);
        CHECK_EQ(gate.snapshot().returned, std::size_t{1});
        CHECK_EQ(gate.snapshot().total, std::size_t{1});
        CHECK(gate.last_reason() == JournaledGateReason::None);
    }
}
