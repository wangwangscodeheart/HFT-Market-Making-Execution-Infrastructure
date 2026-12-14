#include "p03/local_sim_journaled_runtime.hpp"
#include <filesystem>
#include <fstream>
#include <string>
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

LocalSimJournaledConfig make_config() {
    CoreConfig core = make_core();
    LocalSimJournaledConfig config{core, make_peer(core)};
    config.profile.simulation_profile = std::string(local_sim_dispatch_profile);
    config.profile.simulation_session = "localsim.probe.session";
    config.profile.session_epoch = 1;
    config.profile.dispatch_epoch = 1;
    config.profile.authorization_ttl = 5000;
    config.profile.recovery_epoch = RecoveryEpoch{1};
    config.profile.loss_generation = LossGeneration{};
    config.profile.latch_version = GateLatchVersion{1};
    config.profile.run_id = "localsim.probe.run";
    config.capacity = 64;
    return config;
}

std::wstring arg(int argc, wchar_t** argv, const std::wstring& name) {
    for (int index = 1; index + 1 < argc; index += 2) {
        if (name == argv[index]) return argv[index + 1];
    }
    return {};
}

void write_text(const std::filesystem::path& path, const std::string& text) {
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    out << text;
    out.flush();
}

} // namespace

int wmain(int argc, wchar_t** argv) {
    const auto journal_text = arg(argc, argv, L"--journal");
    const auto phase_text = arg(argc, argv, L"--phase");
    if (journal_text.empty() || phase_text.empty()) return 2;
    const auto config = make_config();
    LocalSimJournaledRuntime runtime(config);
    if (runtime.start(std::filesystem::path(journal_text)) != Error::None) return 3;
    if (runtime.reference_mark(4000, 1000).error != CoordinatorError::None) return 4;
    SubmitOrder buy;
    buy.intent = OrderIntent{config.core.anchor.account, config.core.contract.instrument,
                             config.core.anchor.day, Side::Buy, Offset::Open, 4000, 2};
    buy.session = SessionPoint{config.core.anchor.day, 36000, config.core.anchor.day};
    buy.client_id = ClientOrderId{"probe", "buy-1"};
    buy.strategy = config.core.strategy;
    const auto submitted = runtime.submit_order(buy, 2000);
    if (submitted.error != Error::None || !submitted.order) return 5;
    const auto filled = runtime.execute_fill(*submitted.order, "probe-trade-1", 1, 4000, 3000);
    if (filled.error != Error::None) return 6;
    write_text(std::filesystem::path(phase_text), "ready\n");
    for (;;) Sleep(INFINITE);
}