#include "p03/core_replay.hpp"
#include "p03/local_sim_journaled_runtime.hpp"
#include <algorithm>
#include <atomic>
#include <limits>
#include <memory>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <thread>
#include <utility>
#include <vector>
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <psapi.h>

using namespace p03;

namespace {

CoreConfig make_core() {
    const TradingDay day{20261206};
    Contract contract{"rb2701", "RB", "SHFE", "contract.v1", day,
                      3900, 4100, 1, 1, 10, 1, true};
    TradingCalendar calendar("cal.v1", {{day, 0, 86400, day}});
    PositionAnchor anchor{"acct", "rb2701", day, 1, "fixture.day.v1", {0, 0, 0, 0}};
    RiskLimits risk;
    risk.max_mark_age = 1'000'000;
    return CoreConfig{7, 1, contract, std::move(calendar), anchor, risk,
                      CapacityLimits{}, StrategyId{"fixture.default.strategy"},
                      TradeEvidenceMode::Simulator};
}

SimConfig make_peer(const CoreConfig& core) {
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

LocalSimJournaledConfig make_runtime_config() {
    CoreConfig core = make_core();
    LocalSimJournaledConfig config{core, make_peer(core)};
    config.profile.simulation_profile = std::string(local_sim_dispatch_profile);
    config.profile.simulation_session = "localsim.demo.session";
    config.profile.session_epoch = 1;
    config.profile.dispatch_epoch = 1;
    config.profile.authorization_ttl = 5000;
    config.profile.recovery_epoch = RecoveryEpoch{1};
    config.profile.loss_generation = LossGeneration{};
    config.profile.latch_version = GateLatchVersion{1};
    config.profile.run_id = "localsim.demo.run";
    config.capacity = 64;
    return config;
}

SubmitOrder order(const CoreConfig& core, Side side, Lots quantity, Ticks price,
                  const std::string& client) {
    SubmitOrder value;
    value.intent = OrderIntent{core.anchor.account, core.contract.instrument, core.anchor.day,
                               side, Offset::Open, price, quantity};
    value.session = SessionPoint{core.anchor.day, 36000, core.anchor.day};
    value.client_id = ClientOrderId{"demo", client};
    value.strategy = core.strategy;
    return value;
}

class TimingIo final : public detail::JournalFileIo {
public:
    std::atomic<std::uint64_t> write_calls{0};
    std::atomic<std::uint64_t> flush_calls{0};
    std::atomic<std::uint64_t> write_ns{0};
    std::atomic<std::uint64_t> flush_ns{0};

    detail::JournalIoCreate create_new(const std::filesystem::path& path,
                                       std::uint32_t& os_error) override {
        const HANDLE handle = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW,
                                          FILE_ATTRIBUTE_NORMAL | FILE_FLAG_WRITE_THROUGH,
                                          nullptr);
        if (handle == INVALID_HANDLE_VALUE) {
            os_error = static_cast<std::uint32_t>(GetLastError());
            return {nullptr, JournalFileError::CreateFailed, os_error};
        }
        os_error = 0;
        return {handle, JournalFileError::None, 0};
    }
    bool write(void* handle, std::span<const std::byte> data, std::size_t& written,
               std::uint32_t& os_error) override {
        const auto begin = std::chrono::steady_clock::now();
        DWORD count{};
        if (!WriteFile(static_cast<HANDLE>(handle), data.data(),
                       static_cast<DWORD>(data.size()), &count, nullptr)) {
            written = 0;
            os_error = static_cast<std::uint32_t>(GetLastError());
            return false;
        }
        write_calls.fetch_add(1, std::memory_order_relaxed);
        write_ns.fetch_add(static_cast<std::uint64_t>(
            std::chrono::duration_cast<std::chrono::nanoseconds>(
                std::chrono::steady_clock::now() - begin).count()), std::memory_order_relaxed);
        written = count;
        os_error = 0;
        return true;
    }
    bool flush(void* handle, std::uint32_t& os_error) override {
        const auto begin = std::chrono::steady_clock::now();
        if (!FlushFileBuffers(static_cast<HANDLE>(handle))) {
            os_error = static_cast<std::uint32_t>(GetLastError());
            return false;
        }
        flush_calls.fetch_add(1, std::memory_order_relaxed);
        flush_ns.fetch_add(static_cast<std::uint64_t>(
            std::chrono::duration_cast<std::chrono::nanoseconds>(
                std::chrono::steady_clock::now() - begin).count()), std::memory_order_relaxed);
        os_error = 0;
        return true;
    }
    bool close(void* handle, std::uint32_t& os_error) override {
        if (!CloseHandle(static_cast<HANDLE>(handle))) {
            os_error = static_cast<std::uint32_t>(GetLastError());
            return false;
        }
        os_error = 0;
        return true;
    }
};
struct Stats {
    std::size_t count{};
    double p50{}, p95{}, p99{}, p999{}, max{};
    double throughput_per_sec{};
};

Stats stats(std::vector<double> samples, double elapsed_seconds) {
    Stats result;
    result.count = samples.size();
    if (samples.empty()) return result;
    std::sort(samples.begin(), samples.end());
    const auto percentile = [&samples](double p) {
        const auto index = static_cast<std::size_t>(
            std::min<double>(static_cast<double>(samples.size() - 1),
                             p * static_cast<double>(samples.size())));
        return samples[index];
    };
    result.p50 = percentile(0.50);
    result.p95 = percentile(0.95);
    result.p99 = percentile(0.99);
    result.p999 = percentile(0.999);
    result.max = samples.back();
    result.throughput_per_sec = elapsed_seconds > 0.0
        ? static_cast<double>(samples.size()) / elapsed_seconds
        : 0.0;
    return result;
}

void print_stats(const char* label, const Stats& value) {
    std::cout << label << " n=" << value.count
              << " p50_us=" << value.p50
              << " p95_us=" << value.p95
              << " p99_us=" << value.p99
              << " p999_us=" << value.p999
              << " max_us=" << value.max
              << " throughput_per_sec=" << value.throughput_per_sec << '\n';
}

int run_demo(const std::filesystem::path& journal_path, bool benchmark) {
    const auto config = make_runtime_config();
    LocalSimJournaledRuntime runtime(config);
    if (runtime.start(journal_path) != Error::None) {
        std::cerr << "start failed\n";
        return 1;
    }
    if (runtime.reference_mark(4000, 1000).error != CoordinatorError::None) {
        std::cerr << "reference mark failed\n";
        return 1;
    }

    const auto buy = runtime.submit_order(order(config.core, Side::Buy, 2, 3999, "buy-1"), 2000);
    const auto sell = runtime.submit_order(order(config.core, Side::Sell, 2, 4001, "sell-1"), 3000);
    std::cout << "buy_error=" << static_cast<int>(buy.error)
              << " buy_order=" << (buy.order ? buy.order->serial : 0)
              << " buy_permit=" << (buy.permit ? buy.permit->serial : 0) << '\n';
    std::cout << "sell_error=" << static_cast<int>(sell.error)
              << " sell_order=" << (sell.order ? sell.order->serial : 0)
              << " sell_permit=" << (sell.permit ? sell.permit->serial : 0) << '\n';

    if (buy.order) {
        const auto fill1 = runtime.execute_fill(*buy.order, "demo-trade-1", 1, 3999, 4000);
        const auto fill2 = runtime.execute_fill(*buy.order, "demo-trade-2", 1, 3999, 5000);
        std::cout << "fill1_error=" << static_cast<int>(fill1.error)
                  << " fill2_error=" << static_cast<int>(fill2.error) << '\n';
    }
    if (sell.order) {
        const auto cancel = runtime.cancel(*sell.order, CancelActionId{7, 1}, 6000);
        std::cout << "cancel_error=" << static_cast<int>(cancel.error)
                  << " cancel_reports=" << cancel.reports.size() << '\n';
    }
    const auto query = runtime.query(QueryId{1, 1});
    if (query.snapshot) {
        std::cout << "venue_positions=" << query.snapshot->positions[0]
                  << " venue_frozen=" << query.snapshot->frozen[0]
                  << " venue_orders=" << query.snapshot->orders.size()
                  << " venue_trades=" << query.snapshot->trades.size()
                  << " venue_available=" << query.snapshot->available_budget << '\n';
    }
    const auto gate = runtime.gate_snapshot();
    std::cout << "gate_total=" << gate.total << " returned=" << gate.returned
              << " aborted=" << gate.aborted << " open=" << gate.open
              << " kill=" << gate.kill_active << '\n';

    const auto journal_for_replay = journal_path;
    if (runtime.shutdown() != Error::None) {
        std::cerr << "shutdown failed\n";
        return 1;
    }
    ReplayOptions options;
    options.expected_identity = JournalIdentity{JournalId{"p03.journal.7"}, WriterEpoch{1}};
    options.expected_config = config.core;
    options.expected_run_id = 1;
    const auto replay = replay_journal_file(journal_for_replay, options);
    std::cout << "replay_status=" << static_cast<int>(replay.status)
              << " replay_failure=" << static_cast<int>(replay.failure)
              << " replay_orders="
              << (replay.state_view ? replay.state_view->state().orders.size() : 0)
              << " replay_trades="
              << (replay.state_view ? replay.state_view->state().executions.records().size() : 0)
              << " replay_position="
              << (replay.state_view ? replay.state_view->state().positions.booked()[0] : 0)
              << '\n';

    if (benchmark) {
        constexpr std::size_t core_warmup = 1000;
        constexpr std::size_t core_samples = 1'000'000;
        CoreLoop core(make_core());
        for (std::size_t index = 0; index < core_warmup; ++index) {
            (void)core.step(ReferenceMark{4000}, 1000 + static_cast<LogicalTime>(index * 10));
        }
        std::vector<double> core_us;
        core_us.reserve(core_samples);
        const auto core_start = std::chrono::steady_clock::now();
        for (std::size_t index = 0; index < core_samples; ++index) {
            const auto begin = std::chrono::steady_clock::now();
            const auto step = core.step(ReferenceMark{4000},
                                        100'000 + static_cast<LogicalTime>(index * 10));
            const auto end = std::chrono::steady_clock::now();
            if (step.applied) {
                core_us.push_back(std::chrono::duration<double, std::micro>(end - begin).count());
            }
        }
        const auto core_elapsed = std::chrono::duration<double>(
            std::chrono::steady_clock::now() - core_start).count();
        print_stats("bench_core_step", stats(std::move(core_us), core_elapsed));

        constexpr std::size_t journal_total = 1024;
        constexpr std::size_t batch_size = 64;
        const auto bench_core = make_core();
        std::vector<double> total_us;
        std::vector<double> input_us;
        std::vector<double> gate_update_us;
        std::vector<double> gate_enqueue_us;
        std::vector<double> gate_claim_us;
        std::vector<double> gate_commit_us;
        std::vector<double> venue_us;
        std::vector<double> report_us;
        std::vector<double> flush_us;
        std::vector<double> write_us;
        std::vector<double> flush_calls_per_order;
        const auto run_batch = [&](std::size_t start_index, std::size_t count, bool measure) {
            auto timing = std::make_shared<TimingIo>();
            auto config = make_runtime_config();
            config.journal_io = timing;
            const auto stamp = static_cast<unsigned long long>(
                std::chrono::steady_clock::now().time_since_epoch().count());
            const auto journal = std::filesystem::temp_directory_path() /
                ("p03_r4_demo_bench_" + std::to_string(stamp) + "_" +
                 std::to_string(start_index) + ".journal");
            LocalSimJournaledRuntime bench_runtime(std::move(config));
            if (bench_runtime.start(journal) != Error::None) {
                std::cerr << "bench start failed\n";
                return false;
            }
            if (bench_runtime.reference_mark(4000, 1000).error != CoordinatorError::None) {
                std::cerr << "bench mark failed\n";
                (void)bench_runtime.shutdown();
                std::error_code ignored;
                std::filesystem::remove(journal, ignored);
                return false;
            }
            for (std::size_t index = 0; index < count; ++index) {
                const auto global = start_index + index;
                const auto flush_before = timing->flush_ns.load();
                const auto write_before = timing->write_ns.load();
                const auto flush_calls_before = timing->flush_calls.load();
                const auto result = bench_runtime.submit_order(
                    order(bench_core, Side::Buy, 1, 4000, "bench-" + std::to_string(global)),
                    2000 + static_cast<LogicalTime>(index * 1000));
                if (result.error != Error::None) {
                    std::cerr << "bench order failed at " << global
                              << " error=" << static_cast<int>(result.error) << '\n';
                    (void)bench_runtime.shutdown();
                    std::error_code ignored;
                    std::filesystem::remove(journal, ignored);
                    return false;
                }
                if (measure) {
                    total_us.push_back(static_cast<double>(result.timing.total_ns) / 1000.0);
                    input_us.push_back(static_cast<double>(result.timing.journal_input_ns) / 1000.0);
                    gate_update_us.push_back(static_cast<double>(result.timing.gate_update_ns) / 1000.0);
                    gate_enqueue_us.push_back(static_cast<double>(result.timing.gate_enqueue_ns) / 1000.0);
                    gate_claim_us.push_back(static_cast<double>(result.timing.gate_claim_ns) / 1000.0);
                    gate_commit_us.push_back(static_cast<double>(result.timing.gate_commit_ns) / 1000.0);
                    venue_us.push_back(static_cast<double>(result.timing.venue_call_ns) / 1000.0);
                    report_us.push_back(static_cast<double>(result.timing.report_ns) / 1000.0);
                    flush_us.push_back(static_cast<double>(timing->flush_ns.load() - flush_before) / 1000.0);
                    write_us.push_back(static_cast<double>(timing->write_ns.load() - write_before) / 1000.0);
                    flush_calls_per_order.push_back(
                        static_cast<double>(timing->flush_calls.load() - flush_calls_before));
                }
            }
            (void)bench_runtime.shutdown();
            std::error_code ignored;
            std::filesystem::remove(journal, ignored);
            return true;
        };
        if (!run_batch(0, 4, false)) return 1;
        const auto journal_start = std::chrono::steady_clock::now();
        for (std::size_t batch_start = 0; batch_start < journal_total; batch_start += batch_size) {
            const auto count = std::min(batch_size, journal_total - batch_start);
            if (!run_batch(10'000 + batch_start, count, true)) return 1;
        }
        const auto journal_elapsed = std::chrono::duration<double>(
            std::chrono::steady_clock::now() - journal_start).count();
        print_stats("bench_journaled_order", stats(total_us, journal_elapsed));
        const auto print_segment = [](const char* label, std::vector<double> samples) {
            const auto value = stats(std::move(samples), 0.0);
            std::cout << label << " n=" << value.count
                      << " p50_us=" << value.p50
                      << " p95_us=" << value.p95
                      << " p99_us=" << value.p99
                      << " p999_us=" << value.p999
                      << " max_us=" << value.max << '\n';
        };
        print_segment("bench_journal_input", input_us);
        print_segment("bench_gate_update", gate_update_us);
        print_segment("bench_gate_enqueue", gate_enqueue_us);
        print_segment("bench_gate_claim", gate_claim_us);
        print_segment("bench_gate_commit", gate_commit_us);
        print_segment("bench_venue_call", venue_us);
        print_segment("bench_report_journal", report_us);
        print_segment("bench_flush_total", flush_us);
        print_segment("bench_write_total", write_us);
        print_segment("bench_flush_calls", flush_calls_per_order);
    }
    return 0;
}

std::uint64_t filetime_value(const FILETIME& value) {
    ULARGE_INTEGER parts;
    parts.LowPart = value.dwLowDateTime;
    parts.HighPart = value.dwHighDateTime;
    return parts.QuadPart;
}

struct ResourceSample {
    std::uint64_t process_cpu_100ns{};
    std::uint64_t system_kernel_100ns{};
    std::uint64_t system_user_100ns{};
    std::uint64_t system_idle_100ns{};
    std::uint64_t working_set_bytes{};
    std::uint64_t private_bytes{};
    std::uint64_t peak_working_set_bytes{};
    std::uint32_t handles{};
};

ResourceSample sample_resources() {
    ResourceSample sample;
    FILETIME creation{}, exit_time{}, kernel{}, user{};
    if (GetProcessTimes(GetCurrentProcess(), &creation, &exit_time, &kernel, &user)) {
        sample.process_cpu_100ns = filetime_value(kernel) + filetime_value(user);
    }
    FILETIME idle{}, system_kernel{}, system_user{};
    if (GetSystemTimes(&idle, &system_kernel, &system_user)) {
        sample.system_idle_100ns = filetime_value(idle);
        sample.system_kernel_100ns = filetime_value(system_kernel);
        sample.system_user_100ns = filetime_value(system_user);
    }
    PROCESS_MEMORY_COUNTERS_EX memory{};
    memory.cb = static_cast<DWORD>(sizeof(memory));
    if (K32GetProcessMemoryInfo(GetCurrentProcess(),
            reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&memory),
            static_cast<DWORD>(sizeof(memory)))) {
        sample.working_set_bytes = static_cast<std::uint64_t>(memory.WorkingSetSize);
        sample.private_bytes = static_cast<std::uint64_t>(memory.PrivateUsage);
        sample.peak_working_set_bytes = static_cast<std::uint64_t>(memory.PeakWorkingSetSize);
    }
    DWORD handles{};
    if (GetProcessHandleCount(GetCurrentProcess(), &handles)) sample.handles = handles;
    return sample;
}

double elapsed_cpu_seconds(const ResourceSample& before, const ResourceSample& after) {
    if (after.process_cpu_100ns <= before.process_cpu_100ns) return 0.0;
    return static_cast<double>(after.process_cpu_100ns - before.process_cpu_100ns) / 10'000'000.0;
}

double host_cpu_percent(const ResourceSample& before, const ResourceSample& after) {
    const std::uint64_t before_total = before.system_kernel_100ns + before.system_user_100ns;
    const std::uint64_t after_total = after.system_kernel_100ns + after.system_user_100ns;
    const std::uint64_t total = after_total >= before_total ? after_total - before_total : 0;
    const std::uint64_t idle = after.system_idle_100ns >= before.system_idle_100ns
        ? after.system_idle_100ns - before.system_idle_100ns : 0;
    if (total == 0 || idle > total) return 0.0;
    return 100.0 * static_cast<double>(total - idle) / static_cast<double>(total);
}

struct SoakTotals {
    std::uint64_t windows{}, batches{}, idle_phases{}, cycles{};
    std::uint64_t accepted_orders{}, risk_rejections{}, duplicate_fills{}, failures{};
    std::uint64_t replays_ok{}, replay_failures{};
    double replay_ms{};
    std::uint64_t journal_bytes{}, max_journal_file_bytes{};
    std::uint64_t journal_processed_batches{}, journal_records_acked{};
    std::uint64_t queue_high_water_max{}, max_pending_batches_observed{}, max_in_flight{};
    std::uint64_t queue_waiting_push_max{}, queue_waiting_pop_max{};
    std::uint64_t max_worker_written{}, max_worker_durable{}, max_worker_acknowledged{};
    std::uint64_t max_handles{}, peak_private_bytes{}, peak_working_set_bytes{};
    std::uint64_t worker_state_checks{}, coordinator_state_checks{};
    int last_replay_status{}, last_replay_failure{};
    std::uint64_t last_replay_orders{}, last_replay_trades{};
    std::int64_t last_replay_position{};
    int last_active_replay_status{}, last_active_replay_failure{};
    std::uint64_t last_active_replay_orders{}, last_active_replay_trades{};
    std::int64_t last_active_replay_position{};
};

bool replay_and_remove(const std::filesystem::path& journal, SoakTotals& totals) {
    ReplayOptions options;
    options.expected_identity = JournalIdentity{JournalId{"p03.journal.7"}, WriterEpoch{1}};
    options.expected_config = make_core();
    options.expected_run_id = 1;
    const auto replay_start = std::chrono::steady_clock::now();
    const auto replay = replay_journal_file(journal, options);
    const auto replay_end = std::chrono::steady_clock::now();
    totals.replay_ms += std::chrono::duration<double, std::milli>(replay_end - replay_start).count();
    totals.last_replay_status = static_cast<int>(replay.status);
    totals.last_replay_failure = static_cast<int>(replay.failure);
    if (replay.state_view) {
        const auto& state = replay.state_view->state();
        totals.last_replay_orders = static_cast<std::uint64_t>(state.orders.size());
        totals.last_replay_trades = static_cast<std::uint64_t>(state.executions.records().size());
        totals.last_replay_position = static_cast<std::int64_t>(state.positions.booked()[0]);
    } else {
        totals.last_replay_orders = 0;
        totals.last_replay_trades = 0;
        totals.last_replay_position = 0;
    }
    const bool ok = replay.status == ReplayStatus::Complete &&
                    replay.failure == ReplayFailure::None;
    if (ok) ++totals.replays_ok;
    else ++totals.replay_failures;
    std::error_code ignored;
    std::filesystem::remove(journal, ignored);
    return ok;
}

void record_worker_observation(const JournalWorkerSnapshot& worker, SoakTotals& totals) {
    totals.queue_high_water_max = std::max(
        totals.queue_high_water_max,
        static_cast<std::uint64_t>(worker.admission.queue.high_water));
    const std::uint64_t pending = static_cast<std::uint64_t>(
        worker.admission.queued_batches + worker.admission.in_flight_batches);
    totals.max_pending_batches_observed = std::max(
        totals.max_pending_batches_observed, pending);
    totals.max_in_flight = std::max(
        totals.max_in_flight, static_cast<std::uint64_t>(worker.max_in_flight));
    totals.queue_waiting_push_max = std::max(
        totals.queue_waiting_push_max,
        static_cast<std::uint64_t>(worker.admission.queue.waiting_push));
    totals.queue_waiting_pop_max = std::max(
        totals.queue_waiting_pop_max,
        static_cast<std::uint64_t>(worker.admission.queue.waiting_pop));
}

void accumulate_worker_final(const JournalWorkerSnapshot& worker, SoakTotals& totals) {
    record_worker_observation(worker, totals);
    totals.journal_processed_batches += worker.processed_batches;
    totals.journal_records_acked += worker.acknowledged_sequence;
    totals.max_worker_written = std::max(totals.max_worker_written, worker.written);
    totals.max_worker_durable = std::max(totals.max_worker_durable, worker.durable);
    totals.max_worker_acknowledged = std::max(
        totals.max_worker_acknowledged, worker.acknowledged_sequence);
}

bool run_soak_active_batch(const std::filesystem::path& directory, std::size_t batch_serial,
                           const CoreConfig& core, SoakTotals& totals,
                           std::vector<double>& all_orders,
                           std::vector<double>& window_orders) {
    const auto journal = directory /
        ("batch_" + std::to_string(batch_serial) + ".journal");
    auto config = make_runtime_config();
    LocalSimJournaledRuntime runtime(std::move(config));
    if (runtime.start(journal) != Error::None) {
        std::cerr << "soak start failed batch=" << batch_serial << '\n';
        ++totals.failures;
        ++totals.batches;
        std::error_code ignored;
        std::filesystem::remove(journal, ignored);
        return false;
    }
    bool batch_ok = true;
    if (runtime.reference_mark(4000, 1000).error != CoordinatorError::None) {
        std::cerr << "soak mark failed batch=" << batch_serial << '\n';
        ++totals.failures;
        batch_ok = false;
    } else {
        LogicalTime now = 2000;
        constexpr std::size_t batch_cycles = 20;
        constexpr auto cycle_interval = std::chrono::milliseconds(50);
        for (std::size_t index = 0; index < batch_cycles; ++index) {
            const auto cycle_start = std::chrono::steady_clock::now();
            const std::size_t global = batch_serial * batch_cycles + index;
            ++totals.cycles;
            now += 1000;
            const auto buy = runtime.submit_order(
                order(core, Side::Buy, 2, 4000, "soak-buy-" + std::to_string(global)), now);
            if (buy.error == Error::None && buy.order) {
                ++totals.accepted_orders;
                const double sample = static_cast<double>(buy.timing.total_ns) / 1000.0;
                all_orders.push_back(sample);
                window_orders.push_back(sample);
                now += 1000;
                const auto fill1 = runtime.execute_fill(
                    *buy.order, "soak-" + std::to_string(global) + "-1", 1, 4000, now);
                now += 1000;
                const auto fill2 = runtime.execute_fill(
                    *buy.order, "soak-" + std::to_string(global) + "-2", 1, 4000, now);
                now += 1000;
                const auto duplicate = runtime.execute_fill(
                    *buy.order, "soak-" + std::to_string(global) + "-2", 1, 4000, now);
                if (fill1.error != Error::None || fill2.error != Error::None) {
                    ++totals.failures;
                    batch_ok = false;
                }
                if (duplicate.error == Error::Duplicate) ++totals.duplicate_fills;
                else {
                    ++totals.failures;
                    batch_ok = false;
                }
            } else {
                ++totals.failures;
                batch_ok = false;
                if (totals.failures <= 8) {
                    std::cerr << "soak buy failed batch=" << batch_serial
                              << " index=" << index
                              << " error=" << static_cast<int>(buy.error)
                              << " called=" << buy.called
                              << " detail=" << buy.detail << '\n';
                }
            }
            now += 1000;
            const auto rejected = runtime.submit_order(
                order(core, Side::Buy, 1, 5000, "soak-reject-" + std::to_string(global)), now);
            if (rejected.error != Error::None && !rejected.called) ++totals.risk_rejections;
            else {
                ++totals.failures;
                batch_ok = false;
                if (totals.failures <= 8) {
                    std::cerr << "soak reject unexpected batch=" << batch_serial
                              << " error=" << static_cast<int>(rejected.error)
                              << " called=" << rejected.called << '\n';
                }
            }
            now += 1000;
            const auto sell = runtime.submit_order(
                order(core, Side::Sell, 1, 4000, "soak-sell-" + std::to_string(global)), now);
            if (sell.error == Error::None && sell.order) {
                ++totals.accepted_orders;
                const double sample = static_cast<double>(sell.timing.total_ns) / 1000.0;
                all_orders.push_back(sample);
                window_orders.push_back(sample);
                now += 1000;
                const auto cancelled = runtime.cancel(
                    *sell.order,
                    CancelActionId{7, static_cast<std::uint64_t>(index) + 1}, now);
                if (cancelled.error != Error::None) {
                    ++totals.failures;
                    batch_ok = false;
                }
            } else {
                ++totals.failures;
                batch_ok = false;
                if (totals.failures <= 8) {
                    std::cerr << "soak sell failed batch=" << batch_serial
                              << " index=" << index
                              << " error=" << static_cast<int>(sell.error)
                              << " called=" << sell.called
                              << " detail=" << sell.detail << '\n';
                }
            }
            const auto deadline = cycle_start + cycle_interval;
            if (std::chrono::steady_clock::now() < deadline) {
                std::this_thread::sleep_until(deadline);
            }
        }
    }
    const auto before_stop = runtime.coordinator_snapshot();
    record_worker_observation(before_stop.worker_snapshot, totals);
    ++totals.worker_state_checks;
    ++totals.coordinator_state_checks;
    if (before_stop.worker_snapshot.state != JournalWorkerState::Running) {
        ++totals.failures;
        batch_ok = false;
        std::cerr << "soak worker not running before stop batch=" << batch_serial << '\n';
    }
    if (before_stop.state != CoordinatorState::Ready) {
        ++totals.failures;
        batch_ok = false;
        std::cerr << "soak coordinator not ready batch=" << batch_serial << '\n';
    }
    const auto gate = runtime.gate_snapshot();
    if (!gate.open || gate.kill_active || gate.aborted != 0 || gate.unknown != 0 ||
        gate.total != 60 || gate.returned != 60) {
        ++totals.failures;
        batch_ok = false;
        std::cerr << "soak gate state unexpected batch=" << batch_serial
                  << " open=" << gate.open
                  << " kill=" << gate.kill_active
                  << " total=" << gate.total
                  << " returned=" << gate.returned
                  << " aborted=" << gate.aborted
                  << " unknown=" << gate.unknown << '\n';
    }
    if (runtime.shutdown() != Error::None) {
        ++totals.failures;
        batch_ok = false;
        std::cerr << "soak shutdown failed batch=" << batch_serial << '\n';
    }
    const auto after_stop = runtime.coordinator_snapshot();
    const auto& worker = after_stop.worker_snapshot;
    if (worker.state != JournalWorkerState::Stopped || worker.fault.has_value() ||
        worker.phase != JournalWorkerStopPhase::Joined) {
        ++totals.failures;
        batch_ok = false;
        std::cerr << "soak worker stop state unexpected batch=" << batch_serial << '\n';
    }
    accumulate_worker_final(worker, totals);
    std::error_code size_error;
    const auto bytes = std::filesystem::file_size(journal, size_error);
    if (size_error) {
        ++totals.failures;
        batch_ok = false;
        std::cerr << "soak file_size failed batch=" << batch_serial << '\n';
    } else {
        totals.journal_bytes += static_cast<std::uint64_t>(bytes);
        totals.max_journal_file_bytes = std::max(
            totals.max_journal_file_bytes, static_cast<std::uint64_t>(bytes));
    }
    if (!replay_and_remove(journal, totals)) {
        ++totals.failures;
        batch_ok = false;
        std::cerr << "soak replay failed batch=" << batch_serial
                  << " status=" << totals.last_replay_status
                  << " failure=" << totals.last_replay_failure << '\n';
    }
    totals.last_active_replay_status = totals.last_replay_status;
    totals.last_active_replay_failure = totals.last_replay_failure;
    totals.last_active_replay_orders = totals.last_replay_orders;
    totals.last_active_replay_trades = totals.last_replay_trades;
    totals.last_active_replay_position = totals.last_replay_position;
    ++totals.batches;
    return batch_ok;
}

bool run_soak_idle_phase(const std::filesystem::path& directory, std::size_t phase_serial,
                         std::chrono::steady_clock::time_point until, SoakTotals& totals,
                         double& idle_cpu_ms, double& idle_host_cpu_pct,
                         double& idle_seconds) {
    const auto journal = directory /
        ("idle_" + std::to_string(phase_serial) + ".journal");
    auto config = make_runtime_config();
    LocalSimJournaledRuntime runtime(std::move(config));
    if (runtime.start(journal) != Error::None) {
        std::cerr << "soak idle start failed phase=" << phase_serial << '\n';
        ++totals.failures;
        ++totals.idle_phases;
        std::error_code ignored;
        std::filesystem::remove(journal, ignored);
        return false;
    }
    bool ok = true;
    if (runtime.reference_mark(4000, 1000).error != CoordinatorError::None) {
        std::cerr << "soak idle mark failed phase=" << phase_serial << '\n';
        ++totals.failures;
        ok = false;
    }
    const auto before = sample_resources();
    const auto idle_start = std::chrono::steady_clock::now();
    if (until > idle_start) std::this_thread::sleep_until(until);
    const auto idle_end = std::chrono::steady_clock::now();
    const auto after = sample_resources();
    idle_seconds = std::chrono::duration<double>(idle_end - idle_start).count();
    idle_cpu_ms = elapsed_cpu_seconds(before, after) * 1000.0;
    idle_host_cpu_pct = host_cpu_percent(before, after);
    const auto snap = runtime.coordinator_snapshot();
    record_worker_observation(snap.worker_snapshot, totals);
    ++totals.worker_state_checks;
    ++totals.coordinator_state_checks;
    if (snap.worker_snapshot.state != JournalWorkerState::Running ||
        snap.state != CoordinatorState::Ready) {
        ++totals.failures;
        ok = false;
        std::cerr << "soak idle state unexpected phase=" << phase_serial << '\n';
    }
    if (runtime.shutdown() != Error::None) {
        ++totals.failures;
        ok = false;
        std::cerr << "soak idle shutdown failed phase=" << phase_serial << '\n';
    }
    const auto after_stop = runtime.coordinator_snapshot();
    const auto& worker = after_stop.worker_snapshot;
    if (worker.state != JournalWorkerState::Stopped || worker.fault.has_value() ||
        worker.phase != JournalWorkerStopPhase::Joined) {
        ++totals.failures;
        ok = false;
        std::cerr << "soak idle worker stop state unexpected phase=" << phase_serial << '\n';
    }
    accumulate_worker_final(worker, totals);
    std::error_code size_error;
    const auto bytes = std::filesystem::file_size(journal, size_error);
    if (size_error) {
        ++totals.failures;
        ok = false;
        std::cerr << "soak idle file_size failed phase=" << phase_serial << '\n';
    } else {
        totals.journal_bytes += static_cast<std::uint64_t>(bytes);
        totals.max_journal_file_bytes = std::max(
            totals.max_journal_file_bytes, static_cast<std::uint64_t>(bytes));
    }
    if (!replay_and_remove(journal, totals)) {
        ++totals.failures;
        ok = false;
        std::cerr << "soak idle replay failed phase=" << phase_serial
                  << " status=" << totals.last_replay_status
                  << " failure=" << totals.last_replay_failure << '\n';
    }
    ++totals.idle_phases;
    return ok;
}

int run_soak(std::size_t seconds) {
    if (seconds == 0) {
        std::cerr << "soak duration must be positive\n";
        return 1;
    }
    const auto root = std::filesystem::temp_directory_path() /
        ("p03_r4_soak_" + std::to_string(static_cast<unsigned long long>(
            std::chrono::steady_clock::now().time_since_epoch().count())));
    std::error_code fs_error;
    std::filesystem::create_directories(root, fs_error);
    if (fs_error) {
        std::cerr << "soak directory create failed\n";
        return 1;
    }
    const auto core = make_core();
    const auto total_start = std::chrono::steady_clock::now();
    const auto total_end = total_start + std::chrono::seconds(seconds);
    const auto initial_resources = sample_resources();
    SoakTotals totals;
    totals.max_handles = initial_resources.handles;
    totals.peak_private_bytes = initial_resources.private_bytes;
    totals.peak_working_set_bytes = initial_resources.working_set_bytes;
    std::vector<double> all_orders;
    std::size_t serial = 0;
    std::uint64_t window_number = 0;
    std::cout << "soak_start seconds=" << seconds
              << " dir=" << root.string()
              << " cycle_interval_ms=50 batch_cycles=20 window_s=60 active_s=50 idle_s=10\n"
              << std::flush;
    while (std::chrono::steady_clock::now() < total_end) {
        ++window_number;
        const auto window_start = std::chrono::steady_clock::now();
        const auto before_resources = sample_resources();
        const auto base = totals;
        std::vector<double> window_orders;
        const auto nominal_window_end = window_start + std::chrono::seconds(60);
        const auto window_end = nominal_window_end < total_end ? nominal_window_end : total_end;
        const auto nominal_active_end = window_start + std::chrono::seconds(50);
        const auto active_end = nominal_active_end < window_end ? nominal_active_end : window_end;
        const auto active_start = std::chrono::steady_clock::now();
        while (std::chrono::steady_clock::now() + std::chrono::milliseconds(950) <= active_end &&
               std::chrono::steady_clock::now() < total_end) {
            ++serial;
            (void)run_soak_active_batch(root, serial, core, totals, all_orders, window_orders);
        }
        const double active_s = std::chrono::duration<double>(
            std::chrono::steady_clock::now() - active_start).count();
        double idle_cpu_ms = 0.0;
        double idle_host_pct = 0.0;
        double idle_s = 0.0;
        const auto now = std::chrono::steady_clock::now();
        if (window_end > now + std::chrono::milliseconds(100)) {
            ++serial;
            (void)run_soak_idle_phase(root, serial, window_end, totals,
                                      idle_cpu_ms, idle_host_pct, idle_s);
        }
        if (window_end > std::chrono::steady_clock::now()) {
            std::this_thread::sleep_until(window_end);
        }
        const auto window_finish = std::chrono::steady_clock::now();
        const auto after_resources = sample_resources();
        const double window_s = std::chrono::duration<double>(window_finish - window_start).count();
        const double cpu_s = elapsed_cpu_seconds(before_resources, after_resources);
        const double cpu_pct = window_s > 0.0 ? 100.0 * cpu_s / window_s : 0.0;
        const double host_pct = host_cpu_percent(before_resources, after_resources);
        totals.max_handles = std::max(totals.max_handles,
            static_cast<std::uint64_t>(after_resources.handles));
        totals.peak_private_bytes = std::max(totals.peak_private_bytes,
            after_resources.private_bytes);
        totals.peak_working_set_bytes = std::max(totals.peak_working_set_bytes,
            std::max(after_resources.working_set_bytes, after_resources.peak_working_set_bytes));
        ++totals.windows;
        const auto window_stats = stats(window_orders, window_s);
        const double order_throughput = window_s > 0.0
            ? static_cast<double>(window_orders.size()) / window_s : 0.0;
        std::cout << "soak_window=" << window_number
                  << " t_s=" << std::chrono::duration<double>(window_finish - total_start).count()
                  << " window_s=" << window_s
                  << " active_s=" << active_s
                  << " idle_s=" << idle_s
                  << " idle_cpu_ms=" << idle_cpu_ms
                  << " idle_host_cpu_pct=" << idle_host_pct
                  << " cycles=" << (totals.cycles - base.cycles)
                  << " accepted_orders=" << (totals.accepted_orders - base.accepted_orders)
                  << " risk_rejections=" << (totals.risk_rejections - base.risk_rejections)
                  << " duplicate_fills=" << (totals.duplicate_fills - base.duplicate_fills)
                  << " failures=" << (totals.failures - base.failures)
                  << " batches=" << (totals.batches - base.batches)
                  << " idle_phases=" << (totals.idle_phases - base.idle_phases)
                  << " journal_bytes_window=" << (totals.journal_bytes - base.journal_bytes)
                  << " journal_bytes_total=" << totals.journal_bytes
                  << " max_journal_file_bytes=" << totals.max_journal_file_bytes
                  << " replays_ok=" << (totals.replays_ok - base.replays_ok)
                  << " replay_failures=" << (totals.replay_failures - base.replay_failures)
                  << " replay_ms_window=" << (totals.replay_ms - base.replay_ms)
                  << " order_n=" << window_stats.count
                  << " order_p50_us=" << window_stats.p50
                  << " order_p99_us=" << window_stats.p99
                  << " order_max_us=" << window_stats.max
                  << " order_throughput_s=" << order_throughput
                  << " cpu_pct=" << cpu_pct
                  << " host_cpu_pct=" << host_pct
                  << " working_set_kb=" << (after_resources.working_set_bytes / 1024U)
                  << " private_kb=" << (after_resources.private_bytes / 1024U)
                  << " handles=" << after_resources.handles
                  << " queue_high_water_max=" << totals.queue_high_water_max
                  << " pending_batches_observed_max=" << totals.max_pending_batches_observed
                  << " max_in_flight=" << totals.max_in_flight
                  << " queue_waiting_push_max=" << totals.queue_waiting_push_max
                  << " queue_waiting_pop_max=" << totals.queue_waiting_pop_max
                  << " journal_processed_batches=" << totals.journal_processed_batches
                  << " journal_records_acked=" << totals.journal_records_acked
                  << " worker_state_checks=" << totals.worker_state_checks
                  << " coordinator_state_checks=" << totals.coordinator_state_checks
                  << std::endl;
    }
    const auto total_finish = std::chrono::steady_clock::now();
    const double elapsed_s = std::chrono::duration<double>(total_finish - total_start).count();
    const auto final_resources = sample_resources();
    totals.peak_private_bytes = std::max(totals.peak_private_bytes, final_resources.private_bytes);
    totals.peak_working_set_bytes = std::max(
        totals.peak_working_set_bytes,
        std::max(final_resources.working_set_bytes, final_resources.peak_working_set_bytes));
    const auto all_stats = stats(all_orders, elapsed_s);
    const double all_throughput = elapsed_s > 0.0
        ? static_cast<double>(all_orders.size()) / elapsed_s : 0.0;
    std::error_code cleanup_error;
    std::filesystem::remove_all(root, cleanup_error);
    const bool ok = totals.failures == 0 && totals.replay_failures == 0 &&
                    totals.risk_rejections > 0 && totals.accepted_orders > 0 &&
                    totals.duplicate_fills > 0 && cleanup_error.value() == 0;
    std::cout << "soak_summary seconds=" << elapsed_s
              << " windows=" << totals.windows
              << " batches=" << totals.batches
              << " idle_phases=" << totals.idle_phases
              << " cycles=" << totals.cycles
              << " accepted_orders=" << totals.accepted_orders
              << " risk_rejections=" << totals.risk_rejections
              << " duplicate_fills=" << totals.duplicate_fills
              << " failures=" << totals.failures
              << " replays_ok=" << totals.replays_ok
              << " replay_failures=" << totals.replay_failures
              << " replay_ms_total=" << totals.replay_ms
              << " journal_bytes_total=" << totals.journal_bytes
              << " max_journal_file_bytes=" << totals.max_journal_file_bytes
              << " queue_high_water_max=" << totals.queue_high_water_max
              << " pending_batches_observed_max=" << totals.max_pending_batches_observed
              << " max_in_flight=" << totals.max_in_flight
              << " queue_waiting_push_max=" << totals.queue_waiting_push_max
              << " queue_waiting_pop_max=" << totals.queue_waiting_pop_max
              << " journal_processed_batches=" << totals.journal_processed_batches
              << " journal_records_acked=" << totals.journal_records_acked
              << " max_worker_written=" << totals.max_worker_written
              << " max_worker_durable=" << totals.max_worker_durable
              << " max_worker_acknowledged=" << totals.max_worker_acknowledged
              << " order_n=" << all_stats.count
              << " order_p50_us=" << all_stats.p50
              << " order_p95_us=" << all_stats.p95
              << " order_p99_us=" << all_stats.p99
              << " order_p999_us=" << all_stats.p999
              << " order_max_us=" << all_stats.max
              << " order_throughput_s=" << all_throughput
              << " max_handles=" << totals.max_handles
              << " final_handles=" << final_resources.handles
              << " peak_private_kb=" << (totals.peak_private_bytes / 1024U)
              << " final_private_kb=" << (final_resources.private_bytes / 1024U)
              << " peak_working_set_kb=" << (totals.peak_working_set_bytes / 1024U)
              << " final_working_set_kb=" << (final_resources.working_set_bytes / 1024U)
              << " last_replay_status=" << totals.last_replay_status
              << " last_replay_failure=" << totals.last_replay_failure
              << " last_replay_orders=" << totals.last_replay_orders
              << " last_replay_trades=" << totals.last_replay_trades
              << " last_replay_position=" << totals.last_replay_position
              << " last_active_replay_status=" << totals.last_active_replay_status
              << " last_active_replay_failure=" << totals.last_active_replay_failure
              << " last_active_replay_orders=" << totals.last_active_replay_orders
              << " last_active_replay_trades=" << totals.last_active_replay_trades
              << " last_active_replay_position=" << totals.last_active_replay_position
              << " cleanup_ok=" << (cleanup_error.value() == 0 ? 1 : 0)
              << std::endl;
    return ok ? 0 : 1;
}

int run_stress(std::size_t cycles) {
    constexpr std::size_t batch_cycles = 20;
    const auto core = make_core();
    std::vector<double> order_us;
    std::vector<double> cycle_us;
    std::size_t failures = 0;
    std::size_t risk_rejections = 0;
    std::size_t duplicate_fills = 0;
    std::size_t accepted_orders = 0;
    std::size_t completed_cycles = 0;
    const auto all_start = std::chrono::steady_clock::now();
    for (std::size_t batch_start = 0; batch_start < cycles; batch_start += batch_cycles) {
        const std::size_t count = std::min(batch_cycles, cycles - batch_start);
        auto config = make_runtime_config();
        const auto stamp = static_cast<unsigned long long>(
            std::chrono::steady_clock::now().time_since_epoch().count());
        const auto journal = std::filesystem::temp_directory_path() /
            ("p03_r4_stress_" + std::to_string(stamp) + "_" + std::to_string(batch_start) + ".journal");
        LocalSimJournaledRuntime runtime(std::move(config));
        if (runtime.start(journal) != Error::None) {
            std::cerr << "stress start failed\n";
            return 1;
        }
        if (runtime.reference_mark(4000, 1000).error != CoordinatorError::None) {
            std::cerr << "stress mark failed\n";
            return 1;
        }
        LogicalTime now = 2000;
        for (std::size_t index = 0; index < count; ++index) {
            const auto cycle_start = std::chrono::steady_clock::now();
            const auto global = batch_start + index;
            const auto buy = runtime.submit_order(
                order(core, Side::Buy, 2, 4000, "stress-buy-" + std::to_string(global)),
                now += 1000);
            if (buy.error == Error::None && buy.order) {
                ++accepted_orders;
                order_us.push_back(static_cast<double>(buy.timing.total_ns) / 1000.0);
                const auto fill1 = runtime.execute_fill(*buy.order,
                    "stress-" + std::to_string(global) + "-1", 1, 4000, now += 1000);
                const auto fill2 = runtime.execute_fill(*buy.order,
                    "stress-" + std::to_string(global) + "-2", 1, 4000, now += 1000);
                const auto duplicate = runtime.execute_fill(*buy.order,
                    "stress-" + std::to_string(global) + "-2", 1, 4000, now += 1000);
                if (fill1.error != Error::None || fill2.error != Error::None) ++failures;
                if (duplicate.error == Error::Duplicate) ++duplicate_fills;
                else if (duplicate.error != Error::None) ++failures;
            } else {
                if (failures < 8) std::cerr << "stress buy fail global=" << global << " error=" << static_cast<int>(buy.error) << " gate=" << static_cast<int>(buy.gate_reason) << " called=" << buy.called << " detail=" << buy.detail << "\\n";
                ++failures;
            }
            const auto rejected = runtime.submit_order(
                order(core, Side::Buy, 1, 5000, "stress-reject-" + std::to_string(global)),
                now += 1000);
            if (rejected.error != Error::None && !rejected.called) ++risk_rejections;
            else if (rejected.error == Error::None) ++failures;

            const auto sell = runtime.submit_order(
                order(core, Side::Sell, 1, 4000, "stress-sell-" + std::to_string(global)),
                now += 1000);
            if (sell.error == Error::None && sell.order) {
                ++accepted_orders;
                order_us.push_back(static_cast<double>(sell.timing.total_ns) / 1000.0);
                const auto cancel = runtime.cancel(
                    *sell.order, CancelActionId{7, static_cast<std::uint64_t>(index) + 1}, now += 1000);
                if (cancel.error != Error::None) ++failures;
            } else {
                if (failures < 8) std::cerr << "stress sell fail global=" << global << " error=" << static_cast<int>(sell.error) << " gate=" << static_cast<int>(sell.gate_reason) << " called=" << sell.called << " detail=" << sell.detail << "\\n";
                ++failures;
            }
            const auto cycle_end = std::chrono::steady_clock::now();
            cycle_us.push_back(std::chrono::duration<double, std::micro>(cycle_end - cycle_start).count());
            ++completed_cycles;
        }
        (void)runtime.shutdown();
        std::error_code ignored;
        std::filesystem::remove(journal, ignored);
    }
    const auto elapsed = std::chrono::duration<double>(
        std::chrono::steady_clock::now() - all_start).count();
    std::cout << "stress_cycles=" << completed_cycles
              << " stress_accepted_orders=" << accepted_orders
              << " stress_risk_rejections=" << risk_rejections
              << " stress_duplicate_fills=" << duplicate_fills
              << " stress_failures=" << failures
              << " stress_elapsed_s=" << elapsed
              << " stress_cycles_per_sec=" << (elapsed > 0.0 ? completed_cycles / elapsed : 0.0)
              << '\n';
    print_stats("stress_order", stats(order_us, elapsed));
    print_stats("stress_cycle", stats(cycle_us, elapsed));
    return failures == 0 ? 0 : 1;
}

} // namespace

int main(int argc, char** argv) {
    bool benchmark = false;
    std::size_t stress_cycles = 0;
    std::size_t soak_seconds = 0;
    std::filesystem::path journal;
    for (int index = 1; index < argc; ++index) {
        const std::string arg = argv[index];
        if (arg == "--bench") benchmark = true;
        if (arg == "--stress" && index + 1 < argc) {
            try { stress_cycles = std::stoull(argv[++index]); } catch (...) { stress_cycles = 0; }
        }
        if (arg == "--soak" && index + 1 < argc) {
            try { soak_seconds = std::stoull(argv[++index]); } catch (...) { soak_seconds = 0; }
        }
        if (arg == "--journal" && index + 1 < argc) journal = argv[++index];
    }
    if (stress_cycles != 0 && soak_seconds != 0) {
        std::cerr << "--stress and --soak are mutually exclusive\n";
        return 2;
    }
    if (soak_seconds != 0) return run_soak(soak_seconds);
    std::error_code error;
    if (journal.empty()) {
        const auto root = std::filesystem::temp_directory_path() /
            ("p03_r4_demo_" + std::to_string(
                 static_cast<unsigned long long>(std::chrono::steady_clock::now().time_since_epoch().count())));
        std::filesystem::create_directories(root, error);
        journal = root / "demo.journal";
    } else {
        std::filesystem::create_directories(journal.parent_path(), error);
    }
    if (stress_cycles != 0) return run_stress(stress_cycles);
    const int result = run_demo(journal, benchmark);
    return result;
}

