#include "p03/journaled_dispatch_gate.hpp"
#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <iomanip>
#include <iostream>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>
#include <vector>

using namespace p03;

namespace {

constexpr std::uint64_t bench_instance = 7;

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

double ns_between(std::chrono::steady_clock::time_point start,
                  std::chrono::steady_clock::time_point end) {
    return std::chrono::duration<double, std::nano>(end - start).count();
}

struct Metric {
    std::string name;
    std::size_t samples{};
    double p50_ns{};
    double p99_ns{};
    double max_ns{};
    double throughput_per_s{};
};

Metric metric(std::string name, std::vector<double> samples, double span_seconds) {
    Metric result;
    result.name = std::move(name);
    result.samples = samples.size();
    if (samples.empty()) return result;
    std::sort(samples.begin(), samples.end());
    const auto percentile = [&samples](double p) {
        const auto index = static_cast<std::size_t>(
            std::min<double>(static_cast<double>(samples.size() - 1),
                             p * static_cast<double>(samples.size())));
        return samples[index];
    };
    result.p50_ns = percentile(0.50);
    result.p99_ns = percentile(0.99);
    result.max_ns = samples.back();
    result.throughput_per_s = span_seconds > 0.0
        ? static_cast<double>(samples.size()) / span_seconds
        : 0.0;
    return result;
}

RunId bench_run() { return RunId{"localsim-run"}; }

BusinessScope bench_scope() {
    return BusinessScope{"acct", InstrumentKey{"SHFE", "rb2701"},
                         TradingDay{20261206}, 1};
}

JournalIdentity bench_journal() {
    return JournalIdentity{JournalId{"p03.journal.7"}, WriterEpoch{1}};
}

r3::CertificateEvidenceFence bench_fence() {
    r3::CertificateEvidenceFence fence;
    fence.journal = bench_journal();
    fence.run = bench_run();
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

JournaledGateConfig bench_gate_config(std::size_t capacity = 64,
                                      DispatchEndpointKind endpoint =
                                          DispatchEndpointKind::LocalSimulation) {
    JournaledGateConfig config;
    config.instance = bench_instance;
    config.run = bench_run();
    config.scope = bench_scope();
    config.strategy = StrategyId{"fixture.default.strategy"};
    config.dispatch_epoch = DispatchEpoch{1};
    config.endpoint = endpoint;
    config.simulation_profile = std::string(local_sim_dispatch_profile);
    config.simulation_session = "localsim.session.1";
    config.journal_identity = bench_journal();
    config.capacity = capacity;
    return config;
}

JournaledGateJournalEvidence bench_journal_evidence() {
    JournaledGateJournalEvidence evidence;
    evidence.identity = bench_journal();
    evidence.worker_state = JournalWorkerState::Running;
    evidence.faulted = false;
    evidence.snapshot_version = 1;
    evidence.acknowledged_sequence = 10;
    evidence.durable_sequence = 10;
    evidence.last_decision_boundary = JournalBatchBoundary{
        bench_journal(), JournalBatchNumber{1}, JournalSequence{1},
        JournalSequence{10}, JournalSequence{0}};
    return evidence;
}

JournaledGateRecoveryEvidence bench_recovery_evidence() {
    JournaledGateRecoveryEvidence evidence;
    evidence.recovery_epoch = RecoveryEpoch{1};
    evidence.loss_generation = LossGeneration{};
    evidence.latch_version = GateLatchVersion{1};
    evidence.kill_active = false;
    evidence.production_certificate_valid = false;
    evidence.fence = bench_fence();
    return evidence;
}

DispatchAuthorizationFact bench_auth(std::uint64_t seq = 1,
                                     LogicalTime expires = 1000) {
    DispatchAuthorizationFact fact;
    fact.authorization = DispatchAuthorizationId{bench_instance, seq};
    fact.command = CommandId{bench_instance, seq};
    fact.order = OrderId{bench_instance, seq};
    fact.reservation = ReservationId{bench_instance, seq + 1};
    fact.run = bench_run();
    fact.scope = bench_scope();
    fact.dispatch_epoch = DispatchEpoch{1};
    fact.required_prefix = RequiredJournalPrefix{bench_journal(), JournalSequence{10}};
    fact.expires_at = expires;
    fact.strategy = StrategyId{"fixture.default.strategy"};
    return fact;
}

SimulationDispatchAuthorization bench_simulation_auth(std::uint64_t seq = 1,
                                                      LogicalTime expires = 1000) {
    SimulationDispatchAuthorization simulation;
    simulation.authorization = bench_auth(seq, expires);
    simulation.simulation_profile = std::string(local_sim_dispatch_profile);
    simulation.simulation_session = "localsim.session.1";
    simulation.recovery_epoch = RecoveryEpoch{1};
    simulation.loss_generation = LossGeneration{};
    simulation.latch_version = GateLatchVersion{1};
    simulation.evidence_fence = bench_fence();
    simulation.simulation_only = true;
    simulation.production_trust = false;
    return simulation;
}

std::unique_ptr<JournaledDispatchGate> make_open_gate(std::size_t capacity = 64) {
    auto gate = std::make_unique<JournaledDispatchGate>(bench_gate_config(capacity));
    const auto error = gate->update_evidence(bench_journal_evidence(),
                                             bench_recovery_evidence());
    if (error != Error::None) throw std::runtime_error("bench gate evidence failed");
    return gate;
}

Metric measure_timer_overhead() {
    constexpr std::size_t iterations = 20000;
    std::vector<double> samples;
    samples.reserve(iterations);
    const auto start = std::chrono::steady_clock::now();
    for (std::size_t index = 0; index < iterations; ++index) {
        const auto begin = std::chrono::steady_clock::now();
        const auto end = std::chrono::steady_clock::now();
        samples.push_back(ns_between(begin, end));
    }
    const auto elapsed =
        std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
    return metric("timer_overhead", std::move(samples), elapsed);
}

std::vector<Metric> measure_valid_flow() {
    constexpr std::size_t gate_count = 128;
    constexpr std::size_t per_gate = 64;
    std::vector<SimulationDispatchAuthorization> auths;
    auths.reserve(per_gate);
    for (std::uint64_t seq = 1; seq <= per_gate; ++seq) {
        auths.push_back(bench_simulation_auth(seq));
    }
    std::vector<std::unique_ptr<JournaledDispatchGate>> gates;
    gates.reserve(gate_count);
    for (std::size_t index = 0; index < gate_count; ++index) {
        gates.push_back(make_open_gate(per_gate));
    }

    std::vector<double> enqueue_samples;
    enqueue_samples.reserve(gate_count * per_gate);
    auto enqueue_start = std::chrono::steady_clock::now();
    for (auto& gate : gates) {
        for (std::size_t slot = 0; slot < per_gate; ++slot) {
            const auto begin = std::chrono::steady_clock::now();
            const auto decision = gate->enqueue_simulation(auths[slot]);
            const auto end = std::chrono::steady_clock::now();
            enqueue_samples.push_back(ns_between(begin, end));
            if (decision.error != Error::None || !decision.permit) {
                throw std::runtime_error("valid enqueue failed");
            }
        }
    }
    const auto enqueue_span =
        std::chrono::duration<double>(std::chrono::steady_clock::now() - enqueue_start).count();

    std::vector<double> claim_samples;
    claim_samples.reserve(gate_count * per_gate);
    auto claim_start = std::chrono::steady_clock::now();
    for (auto& gate : gates) {
        for (std::size_t slot = 0; slot < per_gate; ++slot) {
            const DispatchPermitId permit{bench_instance,
                                          static_cast<std::uint64_t>(slot + 1)};
            const auto begin = std::chrono::steady_clock::now();
            const auto error = gate->claim(permit, 100);
            const auto end = std::chrono::steady_clock::now();
            claim_samples.push_back(ns_between(begin, end));
            if (error != Error::None) throw std::runtime_error("valid claim failed");
        }
    }
    const auto claim_span =
        std::chrono::duration<double>(std::chrono::steady_clock::now() - claim_start).count();

    std::vector<double> commit_samples;
    commit_samples.reserve(gate_count * per_gate);
    auto commit_start = std::chrono::steady_clock::now();
    for (auto& gate : gates) {
        for (std::size_t slot = 0; slot < per_gate; ++slot) {
            const DispatchPermitId permit{bench_instance,
                                          static_cast<std::uint64_t>(slot + 1)};
            const auto begin = std::chrono::steady_clock::now();
            const auto error = gate->try_commit_call(permit, 100);
            const auto end = std::chrono::steady_clock::now();
            commit_samples.push_back(ns_between(begin, end));
            if (error != Error::None) throw std::runtime_error("valid commit failed");
        }
    }
    const auto commit_span =
        std::chrono::duration<double>(std::chrono::steady_clock::now() - commit_start).count();

    return {metric("valid_local_sim_enqueue", std::move(enqueue_samples), enqueue_span),
            metric("claim", std::move(claim_samples), claim_span),
            metric("try_commit_call", std::move(commit_samples), commit_span)};
}

Metric measure_production_reject() {
    JournaledDispatchGate gate(bench_gate_config(64, DispatchEndpointKind::CtpProduction));
    const auto auth = bench_auth();
    constexpr std::size_t iterations = 200000;
    std::vector<double> samples;
    samples.reserve(iterations);
    const auto start = std::chrono::steady_clock::now();
    for (std::size_t index = 0; index < iterations; ++index) {
        const auto begin = std::chrono::steady_clock::now();
        const auto decision = gate.enqueue_production(auth);
        const auto end = std::chrono::steady_clock::now();
        samples.push_back(ns_between(begin, end));
        if (decision.error != Error::Blocked ||
            decision.reason != JournaledGateReason::ProductionCertificateUnavailable ||
            decision.permit.has_value()) {
            throw std::runtime_error("production reject benchmark invariant failed");
        }
    }
    const auto span =
        std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
    return metric("production_reject", std::move(samples), span);
}

Metric measure_simulation_precheck_reject() {
    auto gate = make_open_gate();
    auto wrong = bench_simulation_auth();
    wrong.simulation_profile = "other.profile";
    constexpr std::size_t iterations = 200000;
    std::vector<double> samples;
    samples.reserve(iterations);
    const auto start = std::chrono::steady_clock::now();
    for (std::size_t index = 0; index < iterations; ++index) {
        const auto begin = std::chrono::steady_clock::now();
        const auto decision = gate->enqueue_simulation(wrong);
        const auto end = std::chrono::steady_clock::now();
        samples.push_back(ns_between(begin, end));
        if (decision.error != Error::Blocked ||
            decision.reason != JournaledGateReason::WrongEnvironment ||
            decision.permit.has_value()) {
            throw std::runtime_error("precheck reject benchmark invariant failed");
        }
    }
    const auto span =
        std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
    return metric("simulation_precheck_reject", std::move(samples), span);
}

Metric measure_last_reason_query() {
    auto gate = make_open_gate();
    constexpr std::size_t iterations = 200000;
    std::vector<double> samples;
    samples.reserve(iterations);
    const auto start = std::chrono::steady_clock::now();
    for (std::size_t index = 0; index < iterations; ++index) {
        const auto begin = std::chrono::steady_clock::now();
        const auto reason = gate->last_reason();
        const auto end = std::chrono::steady_clock::now();
        samples.push_back(ns_between(begin, end));
        (void)reason;
    }
    const auto span =
        std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
    return metric("last_reason_query", std::move(samples), span);
}

struct ConcurrentRejectResult {
    Metric reject;
    Metric diagnostic;
    double wall_seconds{};
};

ConcurrentRejectResult measure_concurrent_diagnostic_and_reject() {
    auto gate = make_open_gate();
    auto wrong = bench_simulation_auth();
    wrong.simulation_profile = "other.profile";
    constexpr std::size_t iterations = 200000;
    std::vector<double> reject_samples;
    std::vector<double> diagnostic_samples;
    reject_samples.reserve(iterations);
    diagnostic_samples.reserve(iterations);
    bool reject_ok = true;
    bool diagnostic_ok = true;
    double reject_span = 0.0;
    double diagnostic_span = 0.0;
    StartBarrier barrier(2);
    std::thread reject_thread([&] {
        barrier.wait();
        const auto start = std::chrono::steady_clock::now();
        for (std::size_t index = 0; index < iterations; ++index) {
            const auto begin = std::chrono::steady_clock::now();
            const auto decision = gate->enqueue_simulation(wrong);
            const auto end = std::chrono::steady_clock::now();
            reject_samples.push_back(ns_between(begin, end));
            if (decision.error != Error::Blocked ||
                decision.reason != JournaledGateReason::WrongEnvironment ||
                decision.permit.has_value()) {
                reject_ok = false;
                break;
            }
        }
        reject_span = std::chrono::duration<double>(
            std::chrono::steady_clock::now() - start).count();
    });
    std::thread diagnostic_thread([&] {
        barrier.wait();
        const auto start = std::chrono::steady_clock::now();
        for (std::size_t index = 0; index < iterations; ++index) {
            const auto begin = std::chrono::steady_clock::now();
            const auto reason = gate->last_reason();
            const auto end = std::chrono::steady_clock::now();
            diagnostic_samples.push_back(ns_between(begin, end));
            (void)reason;
        }
        diagnostic_span = std::chrono::duration<double>(
            std::chrono::steady_clock::now() - start).count();
    });
    reject_thread.join();
    diagnostic_thread.join();
    if (!reject_ok || !diagnostic_ok) {
        throw std::runtime_error("concurrent reject benchmark invariant failed");
    }
    const double wall = std::max(reject_span, diagnostic_span);
    return {metric("concurrent_diagnostic_and_precheck_reject",
                   std::move(reject_samples), wall),
            metric("concurrent_diagnostic_reason_query",
                   std::move(diagnostic_samples), wall),
            wall};
}

struct ConcurrentCommitResult {
    Metric claim;
    Metric commit;
    Metric diagnostic;
    double wall_seconds{};
};

ConcurrentCommitResult measure_concurrent_diagnostic_and_commit() {
    constexpr std::size_t gate_count = 64;
    constexpr std::size_t per_gate = 64;
    std::vector<SimulationDispatchAuthorization> auths;
    auths.reserve(per_gate);
    for (std::uint64_t seq = 1; seq <= per_gate; ++seq) {
        auths.push_back(bench_simulation_auth(seq));
    }
    std::vector<std::unique_ptr<JournaledDispatchGate>> gates;
    gates.reserve(gate_count);
    for (std::size_t index = 0; index < gate_count; ++index) {
        gates.push_back(make_open_gate(per_gate));
    }
    for (auto& gate : gates) {
        for (std::size_t slot = 0; slot < per_gate; ++slot) {
            const auto decision = gate->enqueue_simulation(auths[slot]);
            if (decision.error != Error::None || !decision.permit) {
                throw std::runtime_error("concurrent commit setup failed");
            }
        }
    }
    std::vector<double> claim_samples;
    std::vector<double> commit_samples;
    std::vector<double> diagnostic_samples;
    claim_samples.reserve(gate_count * per_gate);
    commit_samples.reserve(gate_count * per_gate);
    constexpr std::size_t query_count = 200000;
    diagnostic_samples.reserve(query_count);
    bool worker_ok = true;
    double worker_span = 0.0;
    double diagnostic_span = 0.0;
    StartBarrier barrier(2);
    std::thread worker([&] {
        barrier.wait();
        const auto start = std::chrono::steady_clock::now();
        for (auto& gate : gates) {
            for (std::size_t slot = 0; slot < per_gate; ++slot) {
                const DispatchPermitId permit{
                    bench_instance, static_cast<std::uint64_t>(slot + 1)};
                const auto claim_begin = std::chrono::steady_clock::now();
                const auto claim_error = gate->claim(permit, 100);
                const auto claim_end = std::chrono::steady_clock::now();
                claim_samples.push_back(ns_between(claim_begin, claim_end));
                const auto commit_begin = std::chrono::steady_clock::now();
                const auto commit_error = gate->try_commit_call(permit, 100);
                const auto commit_end = std::chrono::steady_clock::now();
                commit_samples.push_back(ns_between(commit_begin, commit_end));
                if (claim_error != Error::None || commit_error != Error::None) {
                    worker_ok = false;
                    break;
                }
            }
            if (!worker_ok) break;
        }
        worker_span = std::chrono::duration<double>(
            std::chrono::steady_clock::now() - start).count();
    });
    std::thread diagnostic([&] {
        barrier.wait();
        const auto start = std::chrono::steady_clock::now();
        for (std::size_t index = 0; index < query_count; ++index) {
            auto& gate = *gates[index % gates.size()];
            const auto begin = std::chrono::steady_clock::now();
            const auto reason = gate.last_reason();
            const auto end = std::chrono::steady_clock::now();
            diagnostic_samples.push_back(ns_between(begin, end));
            (void)reason;
        }
        diagnostic_span = std::chrono::duration<double>(
            std::chrono::steady_clock::now() - start).count();
    });
    worker.join();
    diagnostic.join();
    if (!worker_ok) throw std::runtime_error("concurrent commit benchmark failed");
    const double wall = std::max(worker_span, diagnostic_span);
    return {metric("concurrent_claim", std::move(claim_samples), wall),
            metric("concurrent_try_commit_call", std::move(commit_samples), wall),
            metric("concurrent_diagnostic_during_commit",
                   std::move(diagnostic_samples), wall),
            wall};
}

void write_metric(std::ostream& out, bool& first, const Metric& value) {
    if (!first) out << ",\n";
    first = false;
    out << "    {\"name\":\"" << value.name << "\""
        << ",\"samples\":" << value.samples
        << ",\"p50_ns\":" << value.p50_ns
        << ",\"p99_ns\":" << value.p99_ns
        << ",\"max_ns\":" << value.max_ns
        << ",\"throughput_per_s\":" << value.throughput_per_s << "}";
}

} // namespace

int main(int argc, char** argv) {
    const std::string label = argc > 1 ? argv[1] : "unlabeled";
    try {
        std::vector<Metric> metrics;
        metrics.push_back(measure_timer_overhead());
        auto valid = measure_valid_flow();
        for (auto& item : valid) metrics.push_back(std::move(item));
        metrics.push_back(measure_production_reject());
        metrics.push_back(measure_simulation_precheck_reject());
        metrics.push_back(measure_last_reason_query());
        auto concurrent_reject = measure_concurrent_diagnostic_and_reject();
        metrics.push_back(concurrent_reject.reject);
        metrics.push_back(concurrent_reject.diagnostic);
        auto concurrent_commit = measure_concurrent_diagnostic_and_commit();
        metrics.push_back(concurrent_commit.claim);
        metrics.push_back(concurrent_commit.commit);
        metrics.push_back(concurrent_commit.diagnostic);

        std::cout << std::setprecision(4);
        std::cout << "{\n  \"schema\":\"p03.gate-concurrency-benchmark.v1\",\n"
                  << "  \"label\":\"" << label << "\",\n"
                  << "  \"percentile_index\":\"floor(p*n) clamped to n-1\",\n"
                  << "  \"per_call_timer_included\":true,\n"
                  << "  \"metrics\":[\n";
        bool first = true;
        for (const auto& item : metrics) write_metric(std::cout, first, item);
        std::cout << "\n  ]\n}\n";
    } catch (const std::exception& error) {
        std::cerr << "FAIL gate_concurrency_benchmark: " << error.what() << '\n';
        return 1;
    }
    return 0;
}
