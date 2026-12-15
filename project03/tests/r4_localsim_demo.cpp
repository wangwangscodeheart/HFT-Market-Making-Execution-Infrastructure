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
#include <utility>
#include <vector>
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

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
    std::filesystem::path journal;
    for (int index = 1; index < argc; ++index) {
        const std::string arg = argv[index];
        if (arg == "--bench") benchmark = true;
        if (arg == "--stress" && index + 1 < argc) {
            try { stress_cycles = std::stoull(argv[++index]); } catch (...) { stress_cycles = 0; }
        }
        if (arg == "--journal" && index + 1 < argc) journal = argv[++index];
    }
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

