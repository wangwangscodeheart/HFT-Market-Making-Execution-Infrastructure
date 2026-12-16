#include "p03/journaled_dispatch_gate.hpp"
#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <exception>
#include <functional>
#include <iostream>
#include <mutex>
#include <stdexcept>
#include <thread>
#include <utility>
#include <vector>

using namespace p03;

namespace {

constexpr std::uint64_t probe_instance = 7;
constexpr std::size_t probe_iterations = 20000;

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

void ensure(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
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

RunId probe_run() { return RunId{"localsim-run"}; }

BusinessScope probe_scope() {
    return BusinessScope{"acct", InstrumentKey{"SHFE", "rb2701"},
                         TradingDay{20261206}, 1};
}

JournalIdentity probe_journal() {
    return JournalIdentity{JournalId{"p03.journal.tsan"}, WriterEpoch{1}};
}

r3::CertificateEvidenceFence probe_fence() {
    r3::CertificateEvidenceFence fence;
    fence.journal = probe_journal();
    fence.run = probe_run();
    fence.account = r3b0::ExternalAccountIdentity{"acct", "LOCAL", "LocalSim"};
    fence.day = TradingDay{20261206};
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

JournaledGateConfig probe_gate_config(std::size_t capacity = 64,
                                      DispatchEndpointKind endpoint =
                                          DispatchEndpointKind::LocalSimulation) {
    JournaledGateConfig config;
    config.instance = probe_instance;
    config.run = probe_run();
    config.scope = probe_scope();
    config.strategy = StrategyId{"fixture.default.strategy"};
    config.dispatch_epoch = DispatchEpoch{1};
    config.endpoint = endpoint;
    config.simulation_profile = std::string(local_sim_dispatch_profile);
    config.simulation_session = "localsim.session.1";
    config.journal_identity = probe_journal();
    config.capacity = capacity;
    return config;
}

JournaledGateJournalEvidence probe_journal_evidence() {
    JournaledGateJournalEvidence evidence;
    evidence.identity = probe_journal();
    evidence.worker_state = JournalWorkerState::Running;
    evidence.faulted = false;
    evidence.snapshot_version = 1;
    evidence.acknowledged_sequence = 10;
    evidence.durable_sequence = 10;
    evidence.last_decision_boundary = JournalBatchBoundary{
        probe_journal(), JournalBatchNumber{1}, JournalSequence{1},
        JournalSequence{10}, JournalSequence{0}};
    return evidence;
}

JournaledGateRecoveryEvidence probe_recovery_evidence() {
    JournaledGateRecoveryEvidence evidence;
    evidence.recovery_epoch = RecoveryEpoch{1};
    evidence.loss_generation = LossGeneration{};
    evidence.latch_version = GateLatchVersion{1};
    evidence.kill_active = false;
    evidence.production_certificate_valid = false;
    evidence.fence = probe_fence();
    return evidence;
}

DispatchAuthorizationFact probe_auth(std::uint64_t seq = 1,
                                     LogicalTime expires = 1000) {
    DispatchAuthorizationFact fact;
    fact.authorization = DispatchAuthorizationId{probe_instance, seq};
    fact.command = CommandId{probe_instance, seq};
    fact.order = OrderId{probe_instance, seq};
    fact.reservation = ReservationId{probe_instance, seq + 1};
    fact.run = probe_run();
    fact.scope = probe_scope();
    fact.dispatch_epoch = DispatchEpoch{1};
    fact.required_prefix = RequiredJournalPrefix{probe_journal(), JournalSequence{10}};
    fact.expires_at = expires;
    fact.strategy = StrategyId{"fixture.default.strategy"};
    return fact;
}

SimulationDispatchAuthorization probe_simulation_auth(std::uint64_t seq = 1,
                                                      LogicalTime expires = 1000) {
    SimulationDispatchAuthorization simulation;
    simulation.authorization = probe_auth(seq, expires);
    simulation.simulation_profile = std::string(local_sim_dispatch_profile);
    simulation.simulation_session = "localsim.session.1";
    simulation.recovery_epoch = RecoveryEpoch{1};
    simulation.loss_generation = LossGeneration{};
    simulation.latch_version = GateLatchVersion{1};
    simulation.evidence_fence = probe_fence();
    simulation.simulation_only = true;
    simulation.production_trust = false;
    return simulation;
}

void rejection_probe(JournaledDispatchGate& gate,
                     const SimulationDispatchAuthorization& auth,
                     Error expected_error, JournaledGateReason expected_reason,
                     bool expected_open) {
    run_concurrent({
        [&] {
            for (std::size_t index = 0; index < probe_iterations; ++index) {
                const auto decision = gate.enqueue_simulation(auth);
                if (decision.error != expected_error ||
                    decision.reason != expected_reason || decision.permit.has_value()) {
                    throw std::runtime_error("unexpected precheck decision");
                }
            }
        },
        [&] {
            for (std::size_t index = 0; index < probe_iterations; ++index) {
                const auto reason = gate.last_reason();
                (void)reason;
            }
        },
        [&] {
            for (std::size_t index = 0; index < probe_iterations; ++index) {
                const auto snapshot = gate.snapshot();
                if (snapshot.open != expected_open || snapshot.kill_active ||
                    snapshot.total != 0) {
                    throw std::runtime_error("precheck rejection changed gate state");
                }
            }
        },
    });
}

void production_reject_probe() {
    JournaledDispatchGate gate(probe_gate_config(64, DispatchEndpointKind::CtpProduction));
    const auto auth = probe_auth();
    run_concurrent({
        [&] {
            for (std::size_t index = 0; index < probe_iterations; ++index) {
                const auto decision = gate.enqueue_production(auth);
                if (decision.error != Error::Blocked ||
                    decision.reason !=
                        JournaledGateReason::ProductionCertificateUnavailable ||
                    decision.permit.has_value()) {
                    throw std::runtime_error("production path not fail-closed");
                }
            }
        },
        [&] {
            for (std::size_t index = 0; index < probe_iterations; ++index) {
                const auto reason = gate.last_reason();
                (void)reason;
            }
        },
        [&] {
            for (std::size_t index = 0; index < probe_iterations; ++index) {
                const auto snapshot = gate.snapshot();
                if (snapshot.open || snapshot.kill_active || snapshot.total != 0) {
                    throw std::runtime_error("production rejection changed gate state");
                }
            }
        },
    });
    ensure(!gate.snapshot().open, "production gate opened");
    ensure(gate.snapshot().total == 0, "production gate created permit");
}

void simulation_precheck_probe() {
    {
        JournaledDispatchGate gate(
            probe_gate_config(64, DispatchEndpointKind::CtpProduction));
        rejection_probe(gate, probe_simulation_auth(), Error::Blocked,
                        JournaledGateReason::WrongEnvironment, false);
    }
    JournaledDispatchGate local(probe_gate_config());
    ensure(local.update_evidence(probe_journal_evidence(), probe_recovery_evidence()) ==
               Error::None,
           "evidence update failed");
    auto wrong_profile = probe_simulation_auth();
    wrong_profile.simulation_profile = "other.profile";
    rejection_probe(local, wrong_profile, Error::Blocked,
                    JournaledGateReason::WrongEnvironment, true);
    auto wrong_session = probe_simulation_auth();
    wrong_session.simulation_session = "other.session";
    rejection_probe(local, wrong_session, Error::Blocked,
                    JournaledGateReason::WrongEnvironment, true);
    auto invalid = probe_simulation_auth();
    invalid.schema_version = 2;
    rejection_probe(local, invalid, Error::InvalidInput,
                    JournaledGateReason::InvalidInput, true);
    auto invalid_trust = probe_simulation_auth();
    invalid_trust.production_trust = true;
    rejection_probe(local, invalid_trust, Error::InvalidInput,
                    JournaledGateReason::InvalidInput, true);
    ensure(local.snapshot().open && local.snapshot().total == 0,
           "precheck rejection changed state");
}

void kill_enqueue_evidence_probe() {
    {
        JournaledDispatchGate gate(probe_gate_config());
        ensure(gate.update_evidence(probe_journal_evidence(),
                                    probe_recovery_evidence()) == Error::None,
               "evidence update failed");
        const auto auth = probe_auth();
        run_concurrent({
            [&] {
                for (std::size_t index = 0; index < probe_iterations; ++index) {
                    const auto decision = gate.enqueue_production(auth);
                    if (decision.error != Error::Blocked ||
                        decision.reason !=
                            JournaledGateReason::ProductionCertificateUnavailable ||
                        decision.permit.has_value()) {
                        throw std::runtime_error("production rejection changed under kill");
                    }
                }
            },
            [&] { gate.kill(); },
            [&] {
                for (std::size_t index = 0; index < probe_iterations; ++index) {
                    const auto reason = gate.last_reason();
                    (void)reason;
                }
            },
        });
        ensure(gate.snapshot().kill_active && !gate.snapshot().open &&
                   gate.snapshot().total == 0,
               "kill state inconsistent");
    }
    {
        JournaledDispatchGate gate(probe_gate_config());
        ensure(gate.update_evidence(probe_journal_evidence(),
                                    probe_recovery_evidence()) == Error::None,
               "evidence update failed");
        auto wrong_profile = probe_simulation_auth();
        wrong_profile.simulation_profile = "other.profile";
        const auto journal = probe_journal_evidence();
        const auto recovery = probe_recovery_evidence();
        run_concurrent({
            [&] {
                for (std::size_t index = 0; index < probe_iterations; ++index) {
                    const auto decision = gate.enqueue_simulation(wrong_profile);
                    if (decision.error != Error::Blocked ||
                        decision.reason != JournaledGateReason::WrongEnvironment ||
                        decision.permit.has_value()) {
                        throw std::runtime_error("precheck changed under evidence update");
                    }
                }
            },
            [&] {
                for (std::size_t index = 0; index < 1000; ++index) {
                    if (gate.update_evidence(journal, recovery) != Error::None) {
                        throw std::runtime_error("evidence update failed");
                    }
                }
            },
            [&] {
                for (std::size_t index = 0; index < probe_iterations; ++index) {
                    const auto reason = gate.last_reason();
                    (void)reason;
                }
            },
        });
        ensure(gate.snapshot().open && gate.snapshot().total == 0,
               "evidence update race corrupted gate");
    }
    {
        JournaledDispatchGate gate(probe_gate_config());
        ensure(gate.update_evidence(probe_journal_evidence(),
                                    probe_recovery_evidence()) == Error::None,
               "evidence update failed");
        const auto enqueued = gate.enqueue_simulation(probe_simulation_auth(1));
        ensure(enqueued.error == Error::None && enqueued.permit.has_value(),
               "initial enqueue failed");
        const auto permit = *enqueued.permit;
        const auto enqueued_second = gate.enqueue_simulation(probe_simulation_auth(2));
        ensure(enqueued_second.error == Error::None && enqueued_second.permit.has_value(),
               "second enqueue failed");
        auto invalid = probe_simulation_auth();
        invalid.schema_version = 2;
        run_concurrent({
            [&] {
                for (std::size_t index = 0; index < probe_iterations; ++index) {
                    const auto decision = gate.enqueue_simulation(invalid);
                    if (decision.error != Error::InvalidInput ||
                        decision.reason != JournaledGateReason::InvalidInput ||
                        decision.permit.has_value()) {
                        throw std::runtime_error("invalid input changed under claim/commit");
                    }
                }
            },
            [&] {
                if (gate.claim(permit, 100) != Error::None) {
                    throw std::runtime_error("claim failed");
                }
                if (gate.try_commit_call(permit, 100) != Error::None) {
                    throw std::runtime_error("commit failed");
                }
                if (gate.call_returned(permit) != Error::None) {
                    throw std::runtime_error("return failed");
                }
            },
            [&] {
                for (std::size_t index = 0; index < probe_iterations; ++index) {
                    const auto reason = gate.last_reason();
                    (void)reason;
                    const auto snapshot = gate.snapshot();
                    if (snapshot.queued + snapshot.claimed + snapshot.committed +
                            snapshot.returned + snapshot.aborted != snapshot.total ||
                        snapshot.total != 2) {
                        throw std::runtime_error("snapshot inconsistent");
                    }
                    const auto state = gate.permit(permit);
                    if (state && state->permit != permit) {
                        throw std::runtime_error("permit snapshot identity mismatch");
                    }
                }
            },
        });
        const auto state = gate.permit(permit);
        ensure(state.has_value() &&
                   state->state == DispatchPermitState::CallReturned,
               "permit state not returned");
    }
}

void mixed_snapshot_probe() {
    constexpr std::size_t permit_count = 16;
    JournaledDispatchGate gate(probe_gate_config(64));
    ensure(gate.update_evidence(probe_journal_evidence(), probe_recovery_evidence()) ==
               Error::None,
           "evidence update failed");
    auto auths = std::array<SimulationDispatchAuthorization, permit_count>{};
    for (std::size_t index = 0; index < permit_count; ++index) {
        auths[index] = probe_simulation_auth(static_cast<std::uint64_t>(index + 1));
    }
    std::array<std::atomic<std::uint64_t>, permit_count> serials{};
    for (auto& serial : serials) serial.store(0);
    std::atomic<std::size_t> published{0};
    std::atomic<std::size_t> alive{2};
    run_concurrent({
        [&] {
            for (std::size_t index = 0; index < permit_count; ++index) {
                const auto decision = gate.enqueue_simulation(auths[index]);
                if (decision.error != Error::None || !decision.permit) {
                    throw std::runtime_error("mixed enqueue failed");
                }
                serials[index].store(decision.permit->serial, std::memory_order_release);
                published.store(index + 1, std::memory_order_release);
            }
            alive.fetch_sub(1);
        },
        [&] {
            for (std::size_t index = 0; index < permit_count; ++index) {
                const auto deadline =
                    std::chrono::steady_clock::now() + std::chrono::seconds(10);
                while (published.load(std::memory_order_acquire) < index + 1) {
                    if (std::chrono::steady_clock::now() >= deadline) {
                        throw std::runtime_error("mixed wait timed out");
                    }
                    std::this_thread::yield();
                }
                const DispatchPermitId permit{
                    probe_instance,
                    serials[index].load(std::memory_order_acquire)};
                if (gate.claim(permit, 100) != Error::None) {
                    throw std::runtime_error("mixed claim failed");
                }
                if (gate.try_commit_call(permit, 100) != Error::None) {
                    throw std::runtime_error("mixed commit failed");
                }
                if (gate.call_returned(permit) != Error::None) {
                    throw std::runtime_error("mixed return failed");
                }
            }
            alive.fetch_sub(1);
        },
        [&] {
            const auto deadline =
                std::chrono::steady_clock::now() + std::chrono::seconds(15);
            do {
                const auto snapshot = gate.snapshot();
                if (snapshot.queued + snapshot.claimed + snapshot.committed +
                            snapshot.returned + snapshot.aborted != snapshot.total ||
                    snapshot.total > permit_count || snapshot.kill_active ||
                    snapshot.journal_faulted || !snapshot.open) {
                    throw std::runtime_error("mixed snapshot inconsistent");
                }
                const auto reason = gate.last_reason();
                (void)reason;
                if (std::chrono::steady_clock::now() >= deadline) {
                    throw std::runtime_error("mixed snapshot timed out");
                }
                std::this_thread::yield();
            } while (alive.load(std::memory_order_acquire) != 0);
        },
    });
    const auto snapshot = gate.snapshot();
    ensure(snapshot.total == permit_count && snapshot.returned == permit_count &&
               snapshot.queued == 0 && snapshot.claimed == 0 &&
               snapshot.committed == 0 && snapshot.aborted == 0,
           "mixed final snapshot mismatch");
    ensure(static_cast<std::uint32_t>(gate.last_reason()) <=
               static_cast<std::uint32_t>(JournaledGateReason::UnknownSend),
           "invalid diagnostic reason");
}

} // namespace

int main() {
    try {
        production_reject_probe();
        simulation_precheck_probe();
        kill_enqueue_evidence_probe();
        mixed_snapshot_probe();
    } catch (const std::exception& error) {
        std::cerr << "FAIL r4_gate_tsan_probe: " << error.what() << '\n';
        return 1;
    } catch (...) {
        std::cerr << "FAIL r4_gate_tsan_probe: unknown exception\n";
        return 1;
    }
    std::cout << "PASS r4_gate_tsan_probe\n";
    return 0;
}
