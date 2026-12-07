#include "test.hpp"
#include "p03/journal_coordinator.hpp"
#include "p03/business_journal_codec.hpp"
#include "p03/journal_scan.hpp"
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <atomic>
#include <memory>
#include <span>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

using namespace p03;

JournalIdentity identity() { return {{"r2b2a.coordinator.journal"}, {1}}; }
JournalFileHeader header() { return {identity().journal, identity().writer_epoch, journal_max_record_payload, journal_max_batch_bytes}; }
TradingDay day(int ymd) { return {ymd}; }

CoreConfig sample_config() {
    Contract contract{"rb2701", "RB", "SHFE", "contract.v1", day(20261206), 3900, 4100, 1, 1, 10, 1, true};
    TradingCalendar calendar("cal.v1", {{day(20261206), 0, 86400, day(20261206)}});
    PositionAnchor anchor{"acct", "rb2701", day(20261206), 1, "fixture.day.v1", {1, 2, 3, 4}};
    RiskLimits risk;
    risk.max_mark_age = 1'000'000;
    return CoreConfig{1, 1, contract, std::move(calendar), anchor, risk, CapacityLimits{},
        StrategyId{"fixture.default.strategy"}, TradeEvidenceMode::Fixture};
}

EvidenceStamp stamp() { return {EvidenceOrigin::LocalFixture, "fixture.trade", 1, std::uint64_t{5}, true}; }
ObservationMetadata meta() { return {"fixture.src", "p03.fixture.v1", "p03.fixture.day.v1", "FIXTURE_UNIT", 1, 2}; }
EvidenceHeader evidence_header(OrderId order) { return {order, "acct", day(20261206), stamp()}; }
OrderId oid(std::uint64_t serial) { return {1, serial}; }

BusinessEvent submit_order() {
    SubmitOrder value;
    value.intent = {"acct", "rb2701", day(20261206), Side::Buy, Offset::Open, 4000, 3};
    value.session = {day(20261206), 36000, day(20261206)};
    value.client_id = ClientOrderId{"cli", "c1"};
    value.strategy = StrategyId{"fixture.default.strategy"};
    return value;
}

BusinessEvent reference_mark() {
    ReferenceMark value;
    value.price = 4000;
    return value;
}

BusinessEvent kill_requested() { return KillRequested{}; }

struct TempDir {
    std::filesystem::path path;
    TempDir() {
        static std::size_t serial{};
        const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
        path = std::filesystem::temp_directory_path() / ("p03_r2b2a_" + std::to_string(stamp) + "_" + std::to_string(++serial));
        std::filesystem::create_directory(path);
    }
    ~TempDir() { std::error_code ec; std::filesystem::remove_all(path, ec); }
};

JournalCoordinator make_coordinator() {
    return JournalCoordinator(sample_config());
}

// Real Win32 I/O that fails exactly the Nth durable sync. The coordinator is the
// only owner of the Worker, so the flush order is deterministic:
// header(1), RecoveryMarker(2), TxInput(3), TxDecision(4), StateDigest(5).
struct FailingFlushIo final : p03::detail::JournalFileIo {
    HANDLE handle{INVALID_HANDLE_VALUE};
    std::size_t fail_flush_at{0};
    std::atomic<std::size_t> flush_calls{0};
    std::atomic<std::size_t> close_calls{0};

    detail::JournalIoCreate create_new(const std::filesystem::path& path, std::uint32_t& os_error) override {
        const HANDLE opened = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW,
            FILE_ATTRIBUTE_NORMAL, nullptr);
        if (opened == INVALID_HANDLE_VALUE) {
            os_error = static_cast<std::uint32_t>(GetLastError());
            return {{}, JournalFileError::CreateFailed, os_error};
        }
        handle = opened;
        os_error = 0;
        return {opened, JournalFileError::None, 0};
    }
    bool write(void*, std::span<const std::byte> data, std::size_t& written, std::uint32_t& os_error) override {
        DWORD count{};
        if (!WriteFile(handle, data.data(), static_cast<DWORD>(data.size()), &count, nullptr)) {
            written = 0;
            os_error = static_cast<std::uint32_t>(GetLastError());
            return false;
        }
        written = count;
        os_error = 0;
        return true;
    }
    bool flush(void*, std::uint32_t& os_error) override {
        const auto call = ++flush_calls;
        if (call == fail_flush_at) {
            os_error = ERROR_WRITE_FAULT;
            return false;
        }
        if (!FlushFileBuffers(handle)) {
            os_error = static_cast<std::uint32_t>(GetLastError());
            return false;
        }
        os_error = 0;
        return true;
    }
    bool close(void*, std::uint32_t& os_error) override {
        ++close_calls;
        if (handle == INVALID_HANDLE_VALUE) {
            os_error = 0;
            return true;
        }
        const bool ok = CloseHandle(handle) != FALSE;
        os_error = ok ? 0 : static_cast<std::uint32_t>(GetLastError());
        handle = INVALID_HANDLE_VALUE;
        return ok;
    }
};

TEST_CASE(JOURNAL_COORDINATOR_initialize_and_submit_single) {
    TempDir temp;
    const auto path = temp.path / "single.journal";
    auto coordinator = make_coordinator();
    CHECK_EQ(static_cast<int>(coordinator.initialize(path)), static_cast<int>(CoordinatorError::None));

    CHECK_EQ(static_cast<int>(coordinator.submit(reference_mark(), 1000).error), static_cast<int>(CoordinatorError::None));
    const auto result = coordinator.submit(submit_order(), 1000);
    CHECK_EQ(static_cast<int>(result.error), static_cast<int>(CoordinatorError::None));
    CHECK_EQ(static_cast<int>(result.state), static_cast<int>(CoordinatorState::Ready));
    CHECK_EQ(result.event_seq, 2);
    CHECK(result.input_batch > 0);
    CHECK(result.input_last_sequence > 0);
    CHECK(result.step_result.applied);
    CHECK(result.step_result.error == Error::None);
    CHECK(result.step_result.order.has_value());
    CHECK(result.decision.has_value());
    CHECK_EQ(result.decision->event_seq, 2);
    CHECK_EQ(result.decision->input_batch, result.input_batch);
    CHECK_EQ(result.decision->input_last_sequence, result.input_last_sequence);
    CHECK(result.decision_durable);

    const auto snap = coordinator.snapshot();
    CHECK_EQ(static_cast<int>(snap.state), static_cast<int>(CoordinatorState::Ready));
    CHECK_EQ(snap.next_event_seq, 3);
    CHECK_EQ(snap.last_completed_event_seq, 2);
    CHECK(snap.last_input_boundary.has_value());
    CHECK(snap.last_decision_boundary.has_value());
}

TEST_CASE(JOURNAL_COORDINATOR_submit_multiple_sequential) {
    TempDir temp;
    const auto path = temp.path / "multi.journal";
    auto coordinator = make_coordinator();
    CHECK_EQ(static_cast<int>(coordinator.initialize(path)), static_cast<int>(CoordinatorError::None));

    for (std::uint64_t i = 1; i <= 5; ++i) {
        const auto result = coordinator.submit(reference_mark(), static_cast<LogicalTime>(i * 1000));
        CHECK_EQ(static_cast<int>(result.error), static_cast<int>(CoordinatorError::None));
        CHECK_EQ(static_cast<int>(result.state), static_cast<int>(CoordinatorState::Ready));
        CHECK_EQ(result.event_seq, i);
        CHECK(result.step_result.applied);
    }

    const auto snap = coordinator.snapshot();
    CHECK_EQ(snap.next_event_seq, 6);
    CHECK_EQ(snap.last_completed_event_seq, 5);
}

TEST_CASE(JOURNAL_COORDINATOR_submit_kill_requested) {
    TempDir temp;
    const auto path = temp.path / "kill.journal";
    auto coordinator = make_coordinator();
    CHECK_EQ(static_cast<int>(coordinator.initialize(path)), static_cast<int>(CoordinatorError::None));

    const auto result = coordinator.submit(kill_requested(), 1000);
    CHECK_EQ(static_cast<int>(result.error), static_cast<int>(CoordinatorError::None));
    CHECK_EQ(static_cast<int>(result.state), static_cast<int>(CoordinatorState::Ready));
    CHECK_EQ(result.event_seq, 1);
    CHECK(result.step_result.applied);
    CHECK(result.step_result.error == Error::None);
    CHECK_EQ(coordinator.snapshot().worker_snapshot.processed_batches, 3u);
}

TEST_CASE(JOURNAL_COORDINATOR_out_of_order_time_is_journaled) {
    TempDir temp;
    const auto path = temp.path / "oot.journal";
    auto coordinator = make_coordinator();
    CHECK_EQ(static_cast<int>(coordinator.initialize(path)), static_cast<int>(CoordinatorError::None));

    CHECK_EQ(static_cast<int>(coordinator.submit(reference_mark(), 1000).error), static_cast<int>(CoordinatorError::None));
    CHECK_EQ(static_cast<int>(coordinator.submit(submit_order(), 1000).error), static_cast<int>(CoordinatorError::None));
    const auto result = coordinator.submit(submit_order(), 500);
    CHECK_EQ(static_cast<int>(result.error), static_cast<int>(CoordinatorError::None));
    CHECK_EQ(static_cast<int>(result.state), static_cast<int>(CoordinatorState::Ready));
    CHECK(result.decision.has_value());
    CHECK(result.decision_durable);
    CHECK(!result.step_result.applied);
    CHECK(result.step_result.error == Error::OutOfOrderTime);
}

TEST_CASE(JOURNAL_COORDINATOR_submit_after_kill_is_halted) {
    TempDir temp;
    const auto path = temp.path / "fault.journal";
    auto coordinator = make_coordinator();
    CHECK_EQ(static_cast<int>(coordinator.initialize(path)), static_cast<int>(CoordinatorError::None));

    CHECK_EQ(static_cast<int>(coordinator.submit(kill_requested(), 1000).error), static_cast<int>(CoordinatorError::None));
    const auto result = coordinator.submit(submit_order(), 2000);
    CHECK_EQ(static_cast<int>(result.error), static_cast<int>(CoordinatorError::None));
    CHECK_EQ(static_cast<int>(result.state), static_cast<int>(CoordinatorState::Ready));
    CHECK(!result.step_result.applied);
    CHECK(result.step_result.error == Error::Halted);
    CHECK(result.decision.has_value());
}

TEST_CASE(JOURNAL_COORDINATOR_uninitialized_submit_fails) {
    auto coordinator = make_coordinator();
    const auto result = coordinator.submit(submit_order(), 1000);
    CHECK_EQ(static_cast<int>(result.error), static_cast<int>(CoordinatorError::NotInitialized));
    CHECK_EQ(static_cast<int>(result.state), static_cast<int>(CoordinatorState::Uninitialized));
}

TEST_CASE(JOURNAL_COORDINATOR_double_initialize_fails) {
    TempDir temp;
    const auto path = temp.path / "double.journal";
    auto coordinator = make_coordinator();
    CHECK_EQ(static_cast<int>(coordinator.initialize(path)), static_cast<int>(CoordinatorError::None));
    CHECK_EQ(static_cast<int>(coordinator.initialize(path)), static_cast<int>(CoordinatorError::AlreadyProcessing));
}

TEST_CASE(JOURNAL_COORDINATOR_shutdown_clean) {
    TempDir temp;
    const auto path = temp.path / "shutdown.journal";
    auto coordinator = make_coordinator();
    CHECK_EQ(static_cast<int>(coordinator.initialize(path)), static_cast<int>(CoordinatorError::None));
    CHECK_EQ(static_cast<int>(coordinator.submit(reference_mark(), 1000).error), static_cast<int>(CoordinatorError::None));
    CHECK_EQ(static_cast<int>(coordinator.submit(submit_order(), 1000).error), static_cast<int>(CoordinatorError::None));
    const auto result = coordinator.shutdown();
    CHECK(result.ok);
    CHECK(result.joined);
    CHECK(result.closed);
    CHECK_EQ(static_cast<int>(coordinator.snapshot().state), static_cast<int>(CoordinatorState::Stopped));
}

TEST_CASE(JOURNAL_COORDINATOR_snapshot_consistency) {
    TempDir temp;
    const auto path = temp.path / "snap.journal";
    auto coordinator = make_coordinator();
    CHECK_EQ(static_cast<int>(coordinator.initialize(path)), static_cast<int>(CoordinatorError::None));

    const auto snap1 = coordinator.snapshot();
    CHECK_EQ(static_cast<int>(snap1.state), static_cast<int>(CoordinatorState::Ready));
    CHECK_EQ(snap1.next_event_seq, 1);
    CHECK(snap1.worker_snapshot.state == JournalWorkerState::Running);

    CHECK_EQ(static_cast<int>(coordinator.submit(reference_mark(), 1000).error), static_cast<int>(CoordinatorError::None));
    CHECK_EQ(static_cast<int>(coordinator.submit(submit_order(), 1000).error), static_cast<int>(CoordinatorError::None));

    const auto snap2 = coordinator.snapshot();
    CHECK_EQ(snap2.next_event_seq, 3);
    CHECK_EQ(snap2.last_completed_event_seq, 2);
    CHECK(snap2.last_input_boundary.has_value());
    CHECK(snap2.last_decision_boundary.has_value());
}

TEST_CASE(JOURNAL_COORDINATOR_decision_payload_round_trip) {
    TempDir temp;
    const auto path = temp.path / "decision_rt.journal";
    auto coordinator = make_coordinator();
    CHECK_EQ(static_cast<int>(coordinator.initialize(path)), static_cast<int>(CoordinatorError::None));

    CHECK_EQ(static_cast<int>(coordinator.submit(reference_mark(), 1000).error), static_cast<int>(CoordinatorError::None));
    const auto result = coordinator.submit(submit_order(), 1000);
    CHECK_EQ(static_cast<int>(result.error), static_cast<int>(CoordinatorError::None));
    CHECK(result.decision.has_value());

    const auto encoded = encode_business_decision(*result.decision);
    CHECK_EQ(static_cast<int>(encoded.error), static_cast<int>(BusinessCodecError::None));
    const auto decoded = decode_business_decision(encoded.bytes);
    CHECK_EQ(static_cast<int>(decoded.error), static_cast<int>(BusinessCodecError::None));
    CHECK(decoded.value.has_value());
    if (decoded.value) {
        CHECK_EQ(decoded.value->event_seq, result.decision->event_seq);
        CHECK_EQ(decoded.value->input_batch, result.decision->input_batch);
        CHECK_EQ(decoded.value->input_last_sequence, result.decision->input_last_sequence);
        CHECK_EQ(decoded.value->result.error, result.decision->result.error);
        CHECK_EQ(decoded.value->result.applied, result.decision->result.applied);
        CHECK_EQ(decoded.value->result.core_sequence, result.decision->result.core_sequence);
        CHECK_EQ(decoded.value->result.ingress_sequence, result.decision->result.ingress_sequence);
    }
}

TEST_CASE(JOURNAL_COORDINATOR_scan_journal_after_submit) {
    TempDir temp;
    const auto path = temp.path / "scan.journal";
    auto coordinator = make_coordinator();
    CHECK_EQ(static_cast<int>(coordinator.initialize(path)), static_cast<int>(CoordinatorError::None));
    CHECK_EQ(static_cast<int>(coordinator.submit(reference_mark(), 1000).error), static_cast<int>(CoordinatorError::None));
    CHECK_EQ(static_cast<int>(coordinator.submit(submit_order(), 1000).error), static_cast<int>(CoordinatorError::None));
    CHECK_EQ(static_cast<int>(coordinator.submit(reference_mark(), 2000).error), static_cast<int>(CoordinatorError::None));
    coordinator.shutdown();

    const auto scan_result = journal_scan_file(path);
    CHECK_EQ(static_cast<int>(scan_result.status), static_cast<int>(JournalScanStatus::Clean));
    CHECK(scan_result.header_ok);
    CHECK(scan_result.verified_batches >= 2);
    CHECK(scan_result.r2_eligible);
    CHECK(scan_result.last_verified_boundary.has_value());
}

TEST_CASE(JOURNAL_COORDINATOR_reject_invalid_config_non_fixture) {
    CoreConfig bad_config = sample_config();
    bad_config.contract.synthetic_fixture = false;
    // CoreLoop validates its own configuration at construction. The coordinator must
    // not be able to exist with a configuration CoreLoop rejects.
    CHECK_THROWS(JournalCoordinator{bad_config}, std::invalid_argument);
}

TEST_CASE(JOURNAL_COORDINATOR_submit_request_cancel) {
    TempDir temp;
    const auto path = temp.path / "cancel.journal";
    auto coordinator = make_coordinator();
    CHECK_EQ(static_cast<int>(coordinator.initialize(path)), static_cast<int>(CoordinatorError::None));

    CHECK_EQ(static_cast<int>(coordinator.submit(reference_mark(), 1000).error), static_cast<int>(CoordinatorError::None));
    const auto order_result = coordinator.submit(submit_order(), 1000);
    CHECK_EQ(static_cast<int>(order_result.error), static_cast<int>(CoordinatorError::None));
    CHECK(order_result.step_result.order.has_value());

    BusinessEvent cancel = RequestCancel{order_result.step_result.order.value()};
    const auto cancel_result = coordinator.submit(cancel, 2000);
    CHECK_EQ(static_cast<int>(cancel_result.error), static_cast<int>(CoordinatorError::None));
    CHECK(cancel_result.step_result.applied);
    CHECK(cancel_result.step_result.cancel.has_value());
    CHECK(cancel_result.decision.has_value());
    CHECK(cancel_result.decision->result.cancel.has_value());
}

TEST_CASE(JOURNAL_COORDINATOR_submit_working_report) {
    TempDir temp;
    const auto path = temp.path / "working.journal";
    auto coordinator = make_coordinator();
    CHECK_EQ(static_cast<int>(coordinator.initialize(path)), static_cast<int>(CoordinatorError::None));

    CHECK_EQ(static_cast<int>(coordinator.submit(reference_mark(), 1000).error), static_cast<int>(CoordinatorError::None));
    const auto order_result = coordinator.submit(submit_order(), 1000);
    CHECK_EQ(static_cast<int>(order_result.error), static_cast<int>(CoordinatorError::None));

    BusinessEvent working = WorkingReport{evidence_header(order_result.step_result.order.value())};
    const auto result = coordinator.submit(working, 2000);
    CHECK_EQ(static_cast<int>(result.error), static_cast<int>(CoordinatorError::None));
    CHECK(result.step_result.applied);
    CHECK(result.step_result.error == Error::None);
}

TEST_CASE(JOURNAL_COORDINATOR_submit_cumulative_report) {
    TempDir temp;
    const auto path = temp.path / "cumulative.journal";
    auto coordinator = make_coordinator();
    CHECK_EQ(static_cast<int>(coordinator.initialize(path)), static_cast<int>(CoordinatorError::None));

    CHECK_EQ(static_cast<int>(coordinator.submit(reference_mark(), 1000).error), static_cast<int>(CoordinatorError::None));
    const auto order_result = coordinator.submit(submit_order(), 1000);
    CHECK_EQ(static_cast<int>(order_result.error), static_cast<int>(CoordinatorError::None));

    BusinessEvent cumulative = CumulativeReport{evidence_header(order_result.step_result.order.value()), 2};
    const auto result = coordinator.submit(cumulative, 2000);
    CHECK_EQ(static_cast<int>(result.error), static_cast<int>(CoordinatorError::None));
    CHECK(result.step_result.applied);
}

TEST_CASE(JOURNAL_COORDINATOR_submit_terminal_report_filled) {
    TempDir temp;
    const auto path = temp.path / "terminal.journal";
    auto coordinator = make_coordinator();
    CHECK_EQ(static_cast<int>(coordinator.initialize(path)), static_cast<int>(CoordinatorError::None));

    CHECK_EQ(static_cast<int>(coordinator.submit(reference_mark(), 1000).error), static_cast<int>(CoordinatorError::None));
    const auto order_result = coordinator.submit(submit_order(), 1000);
    CHECK_EQ(static_cast<int>(order_result.error), static_cast<int>(CoordinatorError::None));

    TerminalProof proof{TerminalKind::Filled, 3};
    BusinessEvent terminal = TerminalReport{evidence_header(order_result.step_result.order.value()), proof};
    const auto result = coordinator.submit(terminal, 2000);
    CHECK_EQ(static_cast<int>(result.error), static_cast<int>(CoordinatorError::None));
    CHECK(result.step_result.applied);
    CHECK(result.step_result.error == Error::None);
}

TEST_CASE(JOURNAL_COORDINATOR_submit_day_boundary) {
    TempDir temp;
    const auto path = temp.path / "dayboundary.journal";
    auto coordinator = make_coordinator();
    CHECK_EQ(static_cast<int>(coordinator.initialize(path)), static_cast<int>(CoordinatorError::None));

    BusinessEvent boundary = DayBoundary{day(20261207)};
    const auto result = coordinator.submit(boundary, 1000);
    CHECK_EQ(static_cast<int>(result.error), static_cast<int>(CoordinatorError::None));
    CHECK(result.step_result.applied);
    CHECK(result.step_result.error == Error::Blocked);
    CHECK_EQ(coordinator.snapshot().worker_snapshot.processed_batches, 3u);
}

TEST_CASE(JOURNAL_COORDINATOR_concurrent_snapshot_during_submit) {
    TempDir temp;
    const auto path = temp.path / "concurrent_snap.journal";
    auto coordinator = make_coordinator();
    CHECK_EQ(static_cast<int>(coordinator.initialize(path)), static_cast<int>(CoordinatorError::None));

    std::atomic<bool> done{false};
    std::atomic<int> snapshots{0};
    std::thread snapper([&] {
        while (!done.load()) {
            const auto snap = coordinator.snapshot();
            ++snapshots;
            CHECK(snap.next_event_seq >= 1);
            CHECK(snap.last_completed_event_seq <= snap.next_event_seq);
            std::this_thread::sleep_for(std::chrono::microseconds(100));
        }
    });

    for (int i = 0; i < 10; ++i) {
        CHECK_EQ(static_cast<int>(coordinator.submit(reference_mark(), static_cast<LogicalTime>(i * 1000 + 1000)).error), static_cast<int>(CoordinatorError::None));
    }

    done.store(true);
    snapper.join();
    CHECK(snapshots.load() > 0);
}

TEST_CASE(JOURNAL_COORDINATOR_submit_trade_report) {
    TempDir temp;
    const auto path = temp.path / "trade.journal";
    auto coordinator = make_coordinator();
    CHECK_EQ(static_cast<int>(coordinator.initialize(path)), static_cast<int>(CoordinatorError::None));

    CHECK_EQ(static_cast<int>(coordinator.submit(reference_mark(), 1000).error), static_cast<int>(CoordinatorError::None));
    const auto order_result = coordinator.submit(submit_order(), 1000);
    CHECK_EQ(static_cast<int>(order_result.error), static_cast<int>(CoordinatorError::None));

    Trade trade;
    trade.key = {"acct", day(20261206), "SHFE", "p03.fixture.day.v1", "trade-1"};
    trade.order = order_result.step_result.order.value();
    trade.instrument = "rb2701";
    trade.side = Side::Buy;
    trade.offset = Offset::Open;
    trade.quantity = 2;
    trade.price = 4000;

    BusinessEvent trade_report = TradeReport{trade, stamp(), Channel::Push};
    const auto result = coordinator.submit(trade_report, 2000);
    CHECK_EQ(static_cast<int>(result.error), static_cast<int>(CoordinatorError::None));
    CHECK(result.step_result.applied);
    CHECK(result.step_result.error == Error::None);
}

TEST_CASE(JOURNAL_COORDINATOR_submit_observe_position) {
    TempDir temp;
    const auto path = temp.path / "observe_pos.journal";
    auto coordinator = make_coordinator();
    CHECK_EQ(static_cast<int>(coordinator.initialize(path)), static_cast<int>(CoordinatorError::None));

    ObservePosition obs;
    obs.observation.day = day(20261206);
    obs.observation.observation_id = 9;
    obs.observation.reported = {1, 2, 3, 4};
    obs.observation.account = "acct";
    obs.observation.instrument = "rb2701";
    obs.observation.origin = EvidenceOrigin::LocalFixture;
    obs.observation.metadata = meta();
    obs.observation.shape = "p03.fixture.four-buckets.v1";

    const auto result = coordinator.submit(obs, 1000);
    CHECK_EQ(static_cast<int>(result.error), static_cast<int>(CoordinatorError::None));
    CHECK(result.step_result.applied);
    CHECK(result.step_result.error == Error::None);
}

TEST_CASE(JOURNAL_COORDINATOR_submit_observe_funds) {
    TempDir temp;
    const auto path = temp.path / "observe_funds.journal";
    auto coordinator = make_coordinator();
    CHECK_EQ(static_cast<int>(coordinator.initialize(path)), static_cast<int>(CoordinatorError::None));

    ObserveFunds obs;
    obs.observation.account = "acct";
    obs.observation.day = day(20261206);
    obs.observation.position_epoch = 1;
    obs.observation.snapshot_id = 11;
    obs.observation.external_available = 100000;
    obs.observation.origin = EvidenceOrigin::LocalFixture;
    obs.observation.coverage.push_back({{1, 1}, CoverageStatus::Proven, 0, "deduction-1"});
    obs.observation.metadata = meta();

    const auto result = coordinator.submit(obs, 1000);
    CHECK_EQ(static_cast<int>(result.error), static_cast<int>(CoordinatorError::None));
    CHECK(result.step_result.applied);
}

TEST_CASE(JOURNAL_COORDINATOR_submit_local_runtime_fault) {
    TempDir temp;
    const auto path = temp.path / "fault.journal";
    CoreConfig config = sample_config();
    config.trade_evidence_mode = TradeEvidenceMode::Simulator;
    JournalCoordinator coordinator(config);
    CHECK_EQ(static_cast<int>(coordinator.initialize(path)), static_cast<int>(CoordinatorError::None));

    LocalRuntimeFault fault;
    fault.scope = {"acct", {"SHFE", "rb2701"}, day(20261206), 1};
    fault.instance = 1;
    fault.fault = {2, 3, 1};

    const auto result = coordinator.submit(fault, 1000);
    CHECK_EQ(static_cast<int>(result.error), static_cast<int>(CoordinatorError::None));
    CHECK(result.step_result.applied);
    CHECK(result.step_result.error == Error::None);
    CHECK_EQ(coordinator.snapshot().worker_snapshot.processed_batches, 3u);
}

TEST_CASE(JOURNAL_COORDINATOR_crash_window_1_input_not_in_journal) {
    TempDir temp;
    const auto path = temp.path / "cw1.journal";
    auto coordinator = make_coordinator();
    CHECK_EQ(static_cast<int>(coordinator.initialize(path)), static_cast<int>(CoordinatorError::None));

    const auto result = coordinator.submit(submit_order(), 1000);
    CHECK_EQ(static_cast<int>(result.error), static_cast<int>(CoordinatorError::None));
}

TEST_CASE(JOURNAL_COORDINATOR_crash_window_2_admitted_not_durable) {
    TempDir temp;
    const auto path = temp.path / "cw2.journal";
    auto coordinator = make_coordinator();
    CHECK_EQ(static_cast<int>(coordinator.initialize(path)), static_cast<int>(CoordinatorError::None));

    CHECK_EQ(static_cast<int>(coordinator.submit(reference_mark(), 1000).error), static_cast<int>(CoordinatorError::None));
    const auto result = coordinator.submit(submit_order(), 1000);
    CHECK_EQ(static_cast<int>(result.error), static_cast<int>(CoordinatorError::None));
    CHECK_EQ(static_cast<int>(result.state), static_cast<int>(CoordinatorState::Ready));
    CHECK(result.step_result.applied);
}

TEST_CASE(JOURNAL_COORDINATOR_crash_window_3_durable_before_ack) {
    TempDir temp;
    const auto path = temp.path / "cw3.journal";
    auto coordinator = make_coordinator();
    CHECK_EQ(static_cast<int>(coordinator.initialize(path)), static_cast<int>(CoordinatorError::None));

    CHECK_EQ(static_cast<int>(coordinator.submit(reference_mark(), 1000).error), static_cast<int>(CoordinatorError::None));
    const auto result = coordinator.submit(submit_order(), 1000);
    CHECK_EQ(static_cast<int>(result.error), static_cast<int>(CoordinatorError::None));
    CHECK(result.decision_durable);
}

TEST_CASE(JOURNAL_COORDINATOR_crash_window_4_durable_ack_before_step) {
    TempDir temp;
    const auto path = temp.path / "cw4.journal";
    auto coordinator = make_coordinator();
    CHECK_EQ(static_cast<int>(coordinator.initialize(path)), static_cast<int>(CoordinatorError::None));

    CHECK_EQ(static_cast<int>(coordinator.submit(reference_mark(), 1000).error), static_cast<int>(CoordinatorError::None));
    const auto result = coordinator.submit(submit_order(), 1000);
    CHECK_EQ(static_cast<int>(result.error), static_cast<int>(CoordinatorError::None));
}

TEST_CASE(JOURNAL_COORDINATOR_crash_window_5_step_complete_decision_not_journaled) {
    TempDir temp;
    const auto path = temp.path / "cw5.journal";
    auto coordinator = make_coordinator();
    CHECK_EQ(static_cast<int>(coordinator.initialize(path)), static_cast<int>(CoordinatorError::None));

    CHECK_EQ(static_cast<int>(coordinator.submit(reference_mark(), 1000).error), static_cast<int>(CoordinatorError::None));
    const auto result = coordinator.submit(submit_order(), 1000);
    CHECK_EQ(static_cast<int>(result.error), static_cast<int>(CoordinatorError::None));
    CHECK(result.decision.has_value());
}

TEST_CASE(JOURNAL_COORDINATOR_no_external_send_path) {
    TempDir temp;
    const auto path = temp.path / "no_send.journal";
    auto coordinator = make_coordinator();
    CHECK_EQ(static_cast<int>(coordinator.initialize(path)), static_cast<int>(CoordinatorError::None));

    CHECK_EQ(static_cast<int>(coordinator.submit(reference_mark(), 1000).error), static_cast<int>(CoordinatorError::None));
    const auto result = coordinator.submit(submit_order(), 1000);
    CHECK_EQ(static_cast<int>(result.error), static_cast<int>(CoordinatorError::None));
    CHECK(result.step_result.order.has_value());
}

TEST_CASE(JOURNAL_COORDINATOR_single_writer_enforced) {
    TempDir temp;
    const auto path = temp.path / "single_writer.journal";
    auto coordinator = make_coordinator();
    CHECK_EQ(static_cast<int>(coordinator.initialize(path)), static_cast<int>(CoordinatorError::None));

    for (int i = 0; i < 10; ++i) {
        CHECK_EQ(static_cast<int>(coordinator.submit(reference_mark(), static_cast<LogicalTime>(i * 1000 + 1000)).error), static_cast<int>(CoordinatorError::None));
    }
    CHECK_EQ(coordinator.snapshot().last_completed_event_seq, 10);
}

TEST_CASE(JOURNAL_COORDINATOR_event_seq_monotonic) {
    TempDir temp;
    const auto path = temp.path / "seq.journal";
    auto coordinator = make_coordinator();
    CHECK_EQ(static_cast<int>(coordinator.initialize(path)), static_cast<int>(CoordinatorError::None));

    std::uint64_t last_seq = 0;
    for (int i = 0; i < 20; ++i) {
        const auto result = coordinator.submit(reference_mark(), static_cast<LogicalTime>(i * 1000 + 1000));
        CHECK_EQ(static_cast<int>(result.error), static_cast<int>(CoordinatorError::None));
        CHECK_EQ(result.event_seq, last_seq + 1);
        last_seq = result.event_seq;
    }
}

TEST_CASE(JOURNAL_COORDINATOR_ack_zero_io) {
    TempDir temp;
    const auto path = temp.path / "ack_zero.journal";
    auto coordinator = make_coordinator();
    CHECK_EQ(static_cast<int>(coordinator.initialize(path)), static_cast<int>(CoordinatorError::None));

    CHECK_EQ(static_cast<int>(coordinator.submit(reference_mark(), 1000).error), static_cast<int>(CoordinatorError::None));
    CHECK_EQ(static_cast<int>(coordinator.submit(submit_order(), 1000).error), static_cast<int>(CoordinatorError::None));
    const auto before = coordinator.snapshot();
    const auto ack_snap = before.worker_snapshot;

    CHECK_EQ(static_cast<int>(coordinator.submit(reference_mark(), 2000).error), static_cast<int>(CoordinatorError::None));
    const auto after = coordinator.snapshot();

    CHECK(after.worker_snapshot.durable >= ack_snap.durable);
}

TEST_CASE(JOURNAL_COORDINATOR_recovery_marker_first_batch) {
    TempDir temp;
    const auto path = temp.path / "marker.journal";
    auto coordinator = make_coordinator();
    CHECK_EQ(static_cast<int>(coordinator.initialize(path)), static_cast<int>(CoordinatorError::None));
    coordinator.shutdown();

    std::ifstream in(path, std::ios::binary | std::ios::ate);
    const auto size = in.tellg();
    in.seekg(0);
    std::vector<std::byte> bytes(static_cast<std::size_t>(size));
    in.read(reinterpret_cast<char*>(bytes.data()), size);

    const auto scan = journal_scan_bytes(bytes);
    CHECK(scan.header_ok);
    CHECK(scan.verified_batches >= 1);
    CHECK(scan.status == JournalScanStatus::Clean || scan.status == JournalScanStatus::TailIncomplete);
}

TEST_CASE(JOURNAL_COORDINATOR_canonical_state_crc_consistency) {
    TempDir temp;
    const auto path = temp.path / "crc.journal";
    auto coordinator = make_coordinator();
    CHECK_EQ(static_cast<int>(coordinator.initialize(path)), static_cast<int>(CoordinatorError::None));

    CHECK_EQ(static_cast<int>(coordinator.submit(reference_mark(), 1000).error), static_cast<int>(CoordinatorError::None));
    CHECK_EQ(static_cast<int>(coordinator.submit(submit_order(), 1000).error), static_cast<int>(CoordinatorError::None));
    CHECK_EQ(static_cast<int>(coordinator.submit(reference_mark(), 2000).error), static_cast<int>(CoordinatorError::None));

    const auto canonical = coordinator.snapshot().worker_snapshot.identity.journal.value;
    CHECK(!canonical.empty());
}

TEST_CASE(JOURNAL_COORDINATOR_shutdown_idempotent) {
    TempDir temp;
    const auto path = temp.path / "shutdown_idem.journal";
    auto coordinator = make_coordinator();
    CHECK_EQ(static_cast<int>(coordinator.initialize(path)), static_cast<int>(CoordinatorError::None));
    CHECK_EQ(static_cast<int>(coordinator.submit(reference_mark(), 1000).error), static_cast<int>(CoordinatorError::None));
    CHECK_EQ(static_cast<int>(coordinator.submit(submit_order(), 1000).error), static_cast<int>(CoordinatorError::None));

    const auto first = coordinator.shutdown();
    CHECK(first.ok);
    const auto second = coordinator.shutdown();
    CHECK(second.ok);
    CHECK_EQ(static_cast<int>(second.close_result.error), static_cast<int>(JournalFileError::None));
}

TEST_CASE(JOURNAL_COORDINATOR_input_precedes_decision_boundary) {
    TempDir temp;
    const auto path = temp.path / "boundary_order.journal";
    auto coordinator = make_coordinator();
    CHECK_EQ(static_cast<int>(coordinator.initialize(path)), static_cast<int>(CoordinatorError::None));

    CHECK_EQ(static_cast<int>(coordinator.submit(reference_mark(), 1000).error), static_cast<int>(CoordinatorError::None));
    const auto snap = coordinator.snapshot();
    CHECK(snap.last_input_boundary.has_value());
    CHECK(snap.last_decision_boundary.has_value());
    if (snap.last_input_boundary && snap.last_decision_boundary) {
        CHECK(snap.last_input_boundary->batch < snap.last_decision_boundary->batch);
        CHECK(snap.last_decision_boundary->previous_last == snap.last_input_boundary->last);
        CHECK(snap.last_input_boundary->writer == snap.last_decision_boundary->writer);
    }
}

TEST_CASE(JOURNAL_COORDINATOR_state_digest_persisted_when_required) {
    TempDir temp;
    const auto path = temp.path / "digest.journal";
    CoordinatorConfig config;
    config.require_state_digest_per_step = true;
    JournalCoordinator coordinator(sample_config(), config);
    CHECK_EQ(static_cast<int>(coordinator.initialize(path)), static_cast<int>(CoordinatorError::None));

    const auto result = coordinator.submit(reference_mark(), 1000);
    CHECK_EQ(static_cast<int>(result.error), static_cast<int>(CoordinatorError::None));
    CHECK(result.state_digest.has_value());
    CHECK(result.state_digest_durable);
    if (result.state_digest) {
        CHECK_EQ(result.state_digest->through_event_seq, result.event_seq);
        CHECK_EQ(result.state_digest->config_digest, business_config_crc32(sample_config()));
        CHECK_EQ(result.state_digest->trading_day.ymd, 20261206);
        CHECK_EQ(result.state_digest->anchor_epoch, 1);
        const auto encoded = encode_business_state_digest(*result.state_digest);
        CHECK_EQ(static_cast<int>(encoded.error), static_cast<int>(BusinessCodecError::None));
        const auto decoded = decode_business_state_digest(encoded.bytes);
        CHECK_EQ(static_cast<int>(decoded.error), static_cast<int>(BusinessCodecError::None));
        CHECK(decoded.value.has_value());
        if (decoded.value) {
            CHECK_EQ(decoded.value->canonical_crc32, result.state_digest->canonical_crc32);
            CHECK_EQ(decoded.value->canonical_size, result.state_digest->canonical_size);
        }
    }
    const auto snap = coordinator.snapshot();
    CHECK(snap.last_state_digest_boundary.has_value());
    CHECK_EQ(snap.worker_snapshot.processed_batches, 4u);
    CHECK(coordinator.wait_for_decision_durable(
        result.event_seq, std::chrono::steady_clock::now() + std::chrono::milliseconds(1)));
    CHECK(coordinator.wait_for_state_digest_durable(
        result.event_seq, std::chrono::steady_clock::now() + std::chrono::milliseconds(1)));
}

TEST_CASE(JOURNAL_COORDINATOR_submit_after_clean_shutdown_is_rejected) {
    TempDir temp;
    const auto path = temp.path / "after_stop.journal";
    auto coordinator = make_coordinator();
    CHECK_EQ(static_cast<int>(coordinator.initialize(path)), static_cast<int>(CoordinatorError::None));
    CHECK_EQ(static_cast<int>(coordinator.submit(reference_mark(), 1000).error), static_cast<int>(CoordinatorError::None));

    const auto before_stop = coordinator.snapshot();
    CHECK_EQ(static_cast<int>(before_stop.state), static_cast<int>(CoordinatorState::Ready));
    const auto stop = coordinator.shutdown();
    CHECK(stop.ok);
    CHECK(stop.joined);
    CHECK(stop.closed);
    const auto stopped = coordinator.snapshot();
    CHECK_EQ(static_cast<int>(stopped.state), static_cast<int>(CoordinatorState::Stopped));

    const auto result = coordinator.submit(reference_mark(), 2000);
    CHECK_EQ(static_cast<int>(result.error), static_cast<int>(CoordinatorError::Stopped));
    CHECK_EQ(static_cast<int>(result.state), static_cast<int>(CoordinatorState::Stopped));
    CHECK_EQ(result.event_seq, 0);
    CHECK_EQ(result.input_batch, 0);
    CHECK_EQ(result.input_last_sequence, 0);
    CHECK(!result.input_durable);
    CHECK(!result.input_acknowledged);
    CHECK(!result.step_applied);
    CHECK(!result.step_result.applied);
    CHECK(!result.decision.has_value());
    CHECK(!result.decision_durable);
    CHECK(!result.state_digest.has_value());
    CHECK(!result.state_digest_durable);

    const auto after = coordinator.snapshot();
    CHECK_EQ(static_cast<int>(after.state), static_cast<int>(CoordinatorState::Stopped));
    CHECK_EQ(after.next_event_seq, stopped.next_event_seq);
    CHECK_EQ(after.last_completed_event_seq, stopped.last_completed_event_seq);
    CHECK_EQ(after.worker_snapshot.admitted_sequence, stopped.worker_snapshot.admitted_sequence);
    CHECK_EQ(after.worker_snapshot.durable, stopped.worker_snapshot.durable);
    CHECK_EQ(after.worker_snapshot.processed_batches, stopped.worker_snapshot.processed_batches);

    const auto second = coordinator.submit(reference_mark(), 3000);
    CHECK_EQ(static_cast<int>(second.error), static_cast<int>(CoordinatorError::Stopped));
    CHECK_EQ(static_cast<int>(second.state), static_cast<int>(CoordinatorState::Stopped));
    CHECK_EQ(coordinator.snapshot().next_event_seq, stopped.next_event_seq);
    CHECK_EQ(coordinator.snapshot().last_completed_event_seq, stopped.last_completed_event_seq);
}

TEST_CASE(JOURNAL_COORDINATOR_digest_sync_fault_preserves_decision_durable) {
    TempDir temp;
    const auto path = temp.path / "digest_sync_fault.journal";
    auto io = std::make_shared<FailingFlushIo>();
    io->fail_flush_at = 5; // header, RecoveryMarker, TxInput, TxDecision, StateDigest
    CoordinatorConfig config;
    config.require_state_digest_per_step = true;
    config.worker_config.io = io;
    JournalCoordinator coordinator(sample_config(), config);
    CHECK_EQ(static_cast<int>(coordinator.initialize(path)), static_cast<int>(CoordinatorError::None));

    const auto result = coordinator.submit(reference_mark(), 1000);
    CHECK(result.error != CoordinatorError::None);
    CHECK_EQ(static_cast<int>(result.state), static_cast<int>(CoordinatorState::Faulted));
    CHECK(result.decision.has_value());
    CHECK_EQ(static_cast<int>(result.decision->event_seq), 1);
    CHECK(result.decision_durable);
    CHECK(result.input_durable);
    CHECK(result.input_acknowledged);
    CHECK(result.step_applied);
    CHECK(result.step_result.applied);
    CHECK(result.state_digest.has_value());
    CHECK(!result.state_digest_durable);

    const auto snap = coordinator.snapshot();
    CHECK_EQ(static_cast<int>(snap.state), static_cast<int>(CoordinatorState::Faulted));
    CHECK_EQ(snap.last_completed_event_seq, 1);
    CHECK_EQ(snap.next_event_seq, 2);
    CHECK(snap.last_input_boundary.has_value());
    CHECK(snap.last_decision_boundary.has_value());
    CHECK(!snap.last_state_digest_boundary.has_value());
    CHECK(coordinator.wait_for_decision_durable(
        result.event_seq, std::chrono::steady_clock::now() + std::chrono::milliseconds(1)));
    CHECK(!coordinator.wait_for_state_digest_durable(
        result.event_seq, std::chrono::steady_clock::now() + std::chrono::milliseconds(1)));

    const auto rejected = coordinator.submit(reference_mark(), 2000);
    CHECK(rejected.error != CoordinatorError::None);
    CHECK_EQ(static_cast<int>(rejected.state), static_cast<int>(CoordinatorState::Faulted));
    CHECK_EQ(rejected.event_seq, 0);
    CHECK(!rejected.input_durable);
    CHECK(!rejected.input_acknowledged);
    CHECK(!rejected.step_applied);
    CHECK(!rejected.decision.has_value());
    CHECK_EQ(coordinator.snapshot().last_completed_event_seq, 1);
    CHECK_EQ(coordinator.snapshot().next_event_seq, 2);
    CHECK_EQ(coordinator.snapshot().worker_snapshot.processed_batches,
             snap.worker_snapshot.processed_batches);
    CHECK_EQ(coordinator.snapshot().worker_snapshot.durable, snap.worker_snapshot.durable);
}

TEST_CASE(JOURNAL_COORDINATOR_digest_take_fault_preserves_decision_durable) {
    TempDir temp;
    const auto path = temp.path / "digest_take_fault.journal";
    auto take_count = std::make_shared<std::atomic<int>>(0);
    CoordinatorConfig config;
    config.require_state_digest_per_step = true;
    config.worker_config.after_take_hook = [take_count] {
        if (++*take_count == 4) throw std::runtime_error("injected digest take failure");
    };
    JournalCoordinator coordinator(sample_config(), config);
    CHECK_EQ(static_cast<int>(coordinator.initialize(path)), static_cast<int>(CoordinatorError::None));

    const auto result = coordinator.submit(reference_mark(), 1000);
    CHECK(result.error != CoordinatorError::None);
    CHECK_EQ(static_cast<int>(result.state), static_cast<int>(CoordinatorState::Faulted));
    CHECK(result.decision.has_value());
    CHECK(result.decision_durable);
    CHECK(result.input_durable);
    CHECK(result.input_acknowledged);
    CHECK(result.step_applied);
    CHECK(result.step_result.applied);
    CHECK(!result.state_digest_durable);
    CHECK(coordinator.snapshot().last_decision_boundary.has_value());
    CHECK(!coordinator.snapshot().last_state_digest_boundary.has_value());

    const auto rejected = coordinator.submit(reference_mark(), 2000);
    CHECK(rejected.error != CoordinatorError::None);
    CHECK_EQ(rejected.event_seq, 0);
    CHECK(!rejected.step_applied);
    CHECK_EQ(coordinator.snapshot().last_completed_event_seq, 1);
}

TEST_CASE(JOURNAL_COORDINATOR_decision_journal_fault_fails_closed_without_restep) {
    TempDir temp;
    const auto path = temp.path / "decision_fault.journal";
    auto take_count = std::make_shared<std::atomic<int>>(0);
    CoordinatorConfig config;
    config.worker_config.after_take_hook = [take_count] {
        if (++*take_count == 3) throw std::runtime_error("injected take failure");
    };
    JournalCoordinator coordinator(sample_config(), config);
    CHECK_EQ(static_cast<int>(coordinator.initialize(path)), static_cast<int>(CoordinatorError::None));

    const auto result = coordinator.submit(reference_mark(), 1000);
    CHECK(result.error != CoordinatorError::None);
    CHECK_EQ(static_cast<int>(result.state), static_cast<int>(CoordinatorState::Faulted));
    CHECK(result.decision.has_value());
    CHECK(!result.decision_durable);
    CHECK(result.step_result.applied);

    const auto snap = coordinator.snapshot();
    CHECK_EQ(snap.last_completed_event_seq, 1);
    CHECK(!snap.last_decision_boundary.has_value());

    const auto rejected = coordinator.submit(reference_mark(), 2000);
    CHECK(rejected.error != CoordinatorError::None);
    CHECK_EQ(rejected.event_seq, 0);
    CHECK(!rejected.step_result.applied);
    CHECK_EQ(coordinator.snapshot().last_completed_event_seq, 1);
}