#include "../examples/demo_scenario.hpp"
#include "../examples/json_output.hpp"
#include <algorithm>
#include <array>
#include <charconv>
#include <chrono>
#include <iostream>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

namespace {
using namespace p03;
using Clock=std::chrono::steady_clock;
constexpr std::array<std::size_t,4> background_counts{0,8,32,63};
struct Options {std::size_t warmup{20},samples{500};};
std::size_t argument(std::string_view text,std::size_t maximum){
    if(text.empty() || !std::all_of(text.begin(),text.end(),[](char c){return c>='0' && c<='9';}))
        throw std::invalid_argument("positive decimal argument required");
    std::size_t value{};const auto parsed=std::from_chars(text.data(),text.data()+text.size(),value);
    if(parsed.ec!=std::errc{} || parsed.ptr!=text.data()+text.size() || value==0 || value>maximum)
        throw std::invalid_argument("argument outside supported range");
    return value;
}
Options options(int argc,char** argv){
    Options result;bool have_warmup=false,have_samples=false;
    for(int i=1;i<argc;i+=2){
        if(i+1>=argc)throw std::invalid_argument("missing argument value");
        const std::string_view key=argv[i];
        if(key=="--warmup" && !have_warmup){result.warmup=argument(argv[i+1],1000);have_warmup=true;}
        else if(key=="--samples" && !have_samples){result.samples=argument(argv[i+1],10000);have_samples=true;}
        else throw std::invalid_argument("unknown or duplicate argument");
    }
    return result;
}
void require(bool condition,std::string_view message){if(!condition)throw std::logic_error(std::string(message));}
std::uint64_t elapsed(Clock::time_point begin,Clock::time_point end){
    const auto ns=std::chrono::duration_cast<std::chrono::nanoseconds>(end-begin).count();
    require(ns>=0,"steady clock moved backwards");return static_cast<std::uint64_t>(ns);
}
CoreConfig config(){
    auto result=example::standard_filled_order().config;
    result.risk.max_mark_age=1000000;
    return result;
}
SubmitOrder request(const CoreConfig& c,std::string identity,Lots quantity=1){
    return {{c.anchor.account,c.contract.instrument,c.contract.day,Side::Buy,Offset::Open,499,quantity},
        {c.contract.day,9*3600+1,c.contract.day},ClientOrderId{"fixture.attribution",std::move(identity)}};
}
TradeReport fill(const CoreConfig& c,OrderId id,std::string trade_id){
    return {{{c.anchor.account,c.contract.day,c.contract.exchange,std::string(economic_trade_scope(c.trade_evidence_mode)),std::move(trade_id)},
        id,c.contract.instrument,Side::Buy,Offset::Open,1,499},
        {EvidenceOrigin::LocalFixture,"fixture.attribution.trades",1,{},false},Channel::Push};
}
OrderId submit(CoreLoop& core,LogicalTime& at,SubmitOrder input){
    const auto result=core.step(input,at++);
    require(result.error==Error::None && result.applied && result.order.has_value(),"fixture submit failed");
    return *result.order;
}
void setup_step(CoreLoop& core,LogicalTime& at,const BusinessEvent& event){
    const auto result=core.step(event,at++);require(result.error==Error::None && result.applied,"fixture setup step failed");
}
void setup_state(CoreLoop& core,LogicalTime& at,bool filled,std::size_t background){
    setup_step(core,at,ReferenceMark{500});
    for(std::size_t n=0;n<background;++n){
        const auto id=submit(core,at,request(config(),"background-"+std::to_string(n)));
        if(filled)setup_step(core,at,fill(config(),id,"background-fill-"+std::to_string(n)));
    }
}
struct StateFacts {
    std::size_t orders{},trades{};
    Lots booked{},held{};
    Money funds{};
    CoreMode mode{CoreMode::Ready};
    bool unknown{};
    bool operator==(const StateFacts&) const = default;
};
StateFacts facts(const CoreLoop& core){
    const auto& state=core.state();StateFacts result;
    result.orders=state.orders.size();result.trades=state.executions.records().size();
    result.booked=state.positions.booked()[0];result.funds=state.funds.view().local_required;
    for(const auto& [id,order]:state.orders){(void)id;result.held=checked_add(result.held,order.parts().held());}
    result.mode=state.mode;result.unknown=state.unknown_exposure;return result;
}
std::string_view mode_name(CoreMode mode){
    switch(mode){
        case CoreMode::Ready:return "Ready";
        case CoreMode::Killed:return "Killed";
        case CoreMode::ConflictHalted:return "ConflictHalted";
        case CoreMode::BoundaryHalted:return "BoundaryHalted";
        case CoreMode::AwaitDayEvidence:return "AwaitDayEvidence";
        case CoreMode::CapacityHalted:return "CapacityHalted";
    }
    throw std::logic_error("unknown core mode");
}
struct Profile {
    std::string component;
    bool filled{};
    std::size_t background{};
    bool includes_allocation{};
    bool destruction_included{};
    StateFacts state;
    std::vector<std::uint64_t> samples;
};
Profile& add_profile(std::vector<Profile>& profiles,std::string component,bool filled,std::size_t background,
    bool includes_allocation,bool destruction_included,const StateFacts& state){
    profiles.push_back(Profile{std::move(component),filled,background,includes_allocation,destruction_included,state,{}});
    return profiles.back();
}
template<class Sample>
void collect(Profile& profile,const Options& arguments,Sample sample){
    profile.samples.reserve(arguments.samples);
    for(std::size_t iteration=0;iteration<arguments.warmup+arguments.samples;++iteration){
        const auto value=sample();
        if(iteration>=arguments.warmup)profile.samples.push_back(value);
    }
}
void distribution(std::ostream& out,const std::vector<std::uint64_t>& raw){
    require(!raw.empty(),"empty latency sample set");example::json_numbers(out,raw);
    auto sorted=raw;std::sort(sorted.begin(),sorted.end());
    const auto rank=[&](std::size_t numerator,std::size_t denominator){
        return sorted.at((sorted.size()*numerator+denominator-1)/denominator-1);
    };
    out<<",\"min_ns\":"<<sorted.front()<<",\"p50_ns\":"<<rank(50,100)<<",\"p95_ns\":"<<rank(95,100)
        <<",\"p99_ns\":"<<rank(99,100)<<",\"p999_ns\":"<<rank(999,1000)<<",\"max_ns\":"<<sorted.back()
        <<",\"p999_supported\":false";
}
void write_profile(std::ostream& out,const Profile& p){
    out<<"{\"component\":";example::json_text(out,p.component);
    out<<",\"background_state\":";example::json_text(out,p.filled?"filled":"unfilled");
    out<<",\"background_orders\":"<<p.background
        <<",\"measurement_kind\":";example::json_text(out,p.component=="whole_step_control"?"whole_step_calibration":"component_proxy");
    out<<",\"includes_allocation\":"<<(p.includes_allocation?"true":"false")
        <<",\"destruction_included\":"<<(p.destruction_included?"true":"false")
        <<",\"orders\":"<<p.state.orders<<",\"trades\":"<<p.state.trades
        <<",\"booked_lots\":"<<p.state.booked<<",\"held_lots\":"<<p.state.held
        <<",\"funds_required\":"<<p.state.funds<<",\"core_mode\":";example::json_text(out,mode_name(p.state.mode));
    out<<",\"unknown\":"<<(p.state.unknown?"true":"false")
        <<",\"checks_passed\":true,\"samples_ns\":";distribution(out,p.samples);out<<'}';
}
} // namespace

int main(int argc,char** argv){
    Options arguments;
    try{arguments=options(argc,argv);}catch(const std::exception& e){
        std::cerr<<"usage: executable [--warmup 1..1000] [--samples 1..10000]: "<<e.what()<<'\n';return 2;
    }
    try{
        std::vector<Profile> profiles;profiles.reserve(112);
        for(const bool filled:{false,true})for(const std::size_t background:background_counts){
            auto c=config();CoreLoop core(c);LogicalTime at=0;setup_state(core,at,filled,background);
            const auto state=facts(core);
            require(state.orders==background && state.trades==(filled?background:0) &&
                state.booked==(filled?static_cast<Lots>(background):0) &&
                state.held==(filled?0:static_cast<Lots>(background)) &&
                state.funds==static_cast<Money>(background)*102 && state.mode==CoreMode::Ready && !state.unknown,
                "fixture state differs from independent oracle");

            {
                auto& profile=add_profile(profiles,"state_copy",filled,background,true,false,state);
                collect(profile,arguments,[&]{
                    const auto begin=Clock::now();auto copy=core.state();const auto end=Clock::now();
                    require(copy.orders.size()==state.orders,"state copy order count changed");return elapsed(begin,end);
                });
            }
            {
                auto& profile=add_profile(profiles,"state_copy_and_destroy",filled,background,true,true,state);
                collect(profile,arguments,[&]{
                    std::size_t count=0;const auto begin=Clock::now();
                    {auto copy=core.state();count=copy.orders.size();}
                    const auto end=Clock::now();require(count==state.orders,"state copy-and-destroy changed");return elapsed(begin,end);
                });
            }
            {
                auto& profile=add_profile(profiles,"invariant",filled,background,true,false,state);
                collect(profile,arguments,[&]{
                    const auto begin=Clock::now();const auto ok=core.invariant();const auto end=Clock::now();
                    require(ok,"core invariant failed");return elapsed(begin,end);
                });
            }
            {
                auto& profile=add_profile(profiles,"canonical_state",filled,background,true,false,state);
                collect(profile,arguments,[&]{
                    const auto begin=Clock::now();const auto text=core.canonical_state();const auto end=Clock::now();
                    require(!text.empty(),"empty canonical state");return elapsed(begin,end);
                });
            }
            RiskEngine risk(c.risk);const auto& s=core.state();
            {
                const auto expected=core.risk_view();
                auto& profile=add_profile(profiles,"risk_calculate",filled,background,false,false,state);
                collect(profile,arguments,[&]{
                    const auto begin=Clock::now();const auto value=risk.calculate(s.positions,s.orders,s.executions,s.unknown_exposure);const auto end=Clock::now();
                    require(value.booked_net==expected.booked_net && value.min_net==expected.min_net &&
                        value.max_net==expected.max_net && value.gross_bound==expected.gross_bound &&
                        value.exception_lots==expected.exception_lots && value.unknown==expected.unknown &&
                        value.position_deficit==expected.position_deficit && !value.funds_deficit,"risk calculate differs from core");
                    return elapsed(begin,end);
                });
            }
            {
                const auto anchor=ReservationId{c.instance,1};
                auto& profile=add_profile(profiles,"risk_resources",filled,background,true,false,state);
                collect(profile,arguments,[&]{
                    const auto begin=Clock::now();const auto resources=risk.resources(s.positions,s.orders,s.executions,anchor);const auto end=Clock::now();
                    require(resources.size()==state.orders+1,"resource cardinality differs");return elapsed(begin,end);
                });
            }
            {
                const auto risk_view=core.risk_view();const auto funds_view=s.funds.view();
                auto& profile=add_profile(profiles,"risk_check",filled,background,false,false,state);
                collect(profile,arguments,[&]{
                    const auto begin=Clock::now();const auto error=risk.check(risk_view,funds_view);const auto end=Clock::now();
                    require(error==Error::None,"risk check rejected fixture");return elapsed(begin,end);
                });
            }
            {
                auto& profile=add_profile(profiles,"funds_view",filled,background,false,false,state);
                collect(profile,arguments,[&]{
                    const auto begin=Clock::now();const auto view=s.funds.view();const auto end=Clock::now();
                    require(view.local_required==state.funds,"funds view changed");return elapsed(begin,end);
                });
            }
            {
                const auto anchor=ReservationId{c.instance,1};
                const auto resources=risk.resources(s.positions,s.orders,s.executions,anchor);
                auto& profile=add_profile(profiles,"funds_replace_resources",filled,background,true,false,state);
                collect(profile,arguments,[&]{
                    auto funds=s.funds;const auto begin=Clock::now();funds.replace_resources(resources);const auto end=Clock::now();
                    require(funds.resources().size()==state.orders+1,"funds replacement cardinality differs");return elapsed(begin,end);
                });
            }
            {
                const Trade trade{{c.anchor.account,c.contract.day,c.contract.exchange,
                    std::string(economic_trade_scope(c.trade_evidence_mode)),"attribution-classify"},
                    OrderId{c.instance,900001},c.contract.instrument,Side::Buy,Offset::Open,1,499};
                auto& profile=add_profile(profiles,"ledger_classify",filled,background,false,false,state);
                collect(profile,arguments,[&]{
                    const auto begin=Clock::now();const auto disposition=s.executions.classify(trade);const auto end=Clock::now();
                    require(disposition==DedupResult::New,"ledger classify found an unexpected identity");return elapsed(begin,end);
                });
            }
            {
                auto& profile=add_profile(profiles,"ledger_insert",filled,background,true,false,state);
                collect(profile,arguments,[&]{
                    auto ledger=s.executions;
                    const Trade trade{{c.anchor.account,c.contract.day,c.contract.exchange,
                        std::string(economic_trade_scope(c.trade_evidence_mode)),"attribution-insert"},
                        OrderId{c.instance,900002},c.contract.instrument,Side::Buy,Offset::Open,1,499};
                    const auto begin=Clock::now();ledger.insert(trade,LedgerDisposition::Normal);const auto end=Clock::now();
                    require(ledger.records().size()==state.trades+1,"ledger insert cardinality differs");return elapsed(begin,end);
                });
            }
            {
                auto& profile=add_profile(profiles,"position_book",filled,background,false,false,state);
                collect(profile,arguments,[&]{
                    auto positions=s.positions;const auto before=positions.booked()[0];
                    const auto begin=Clock::now();positions.book(Side::Buy,Offset::Open,1);const auto end=Clock::now();
                    require(positions.booked()[0]==before+1,"position book did not add one lot");return elapsed(begin,end);
                });
            }
            {
                const std::array<Lots,4> freezes{1,0,0,0};
                auto& profile=add_profile(profiles,"position_replace_freezes",filled,background,false,false,state);
                collect(profile,arguments,[&]{
                    auto positions=s.positions;const auto begin=Clock::now();positions.replace_freezes(freezes);const auto end=Clock::now();
                    require(positions.frozen()==freezes,"position freeze replacement differs");return elapsed(begin,end);
                });
            }
        }

        const auto oms_config=config();
        const auto oms_facts=StateFacts{};
        auto make_order=[&]{
            return Order{OrderId{oms_config.instance,900001},ReservationId{oms_config.instance,900001},
                OrderIntent{oms_config.anchor.account,oms_config.contract.instrument,oms_config.contract.day,
                    Side::Buy,Offset::Open,499,1},8,std::nullopt,oms_config.strategy};
        };
        const EvidenceStamp stamp{EvidenceOrigin::LocalFixture,"fixture.attribution.orders",1,std::uint64_t{1},true};
        {
            auto& profile=add_profile(profiles,"order_parts",false,0,false,false,oms_facts);
            collect(profile,arguments,[&]{
                auto order=make_order();const auto begin=Clock::now();const auto parts=order.parts();const auto end=Clock::now();
                require(parts.total()==1,"order parts total differs");return elapsed(begin,end);
            });
        }
        {
            auto& profile=add_profile(profiles,"order_observe_cumulative",false,0,true,false,oms_facts);
            collect(profile,arguments,[&]{
                auto order=make_order();const auto begin=Clock::now();const auto error=order.observe_cumulative(1,stamp);const auto end=Clock::now();
                require(error==Error::None,"order cumulative observation failed");return elapsed(begin,end);
            });
        }
        {
            auto& profile=add_profile(profiles,"order_observe_terminal",false,0,false,false,oms_facts);
            collect(profile,arguments,[&]{
                auto order=make_order();const auto begin=Clock::now();const auto error=order.observe_terminal({TerminalKind::Canceled,0});const auto end=Clock::now();
                require(error==Error::None,"order terminal observation failed");return elapsed(begin,end);
            });
        }

        for(const bool filled:{false,true})for(const std::size_t background:{std::size_t{0},std::size_t{63}}){
            auto c=config();CoreLoop core(c);LogicalTime at=0;setup_state(core,at,filled,background);
            const auto state=facts(core);
            auto& profile=add_profile(profiles,"whole_step_control",filled,background,true,true,state);
            collect(profile,arguments,[&]{
                const auto begin=Clock::now();const auto result=core.step(ReferenceMark{501},at++);const auto end=Clock::now();
                require(result.error==Error::None && result.applied,"whole-step control failed");
                require(facts(core)==state,"whole-step control changed fixture state");return elapsed(begin,end);
            });
        }

        std::vector<std::uint64_t> overhead;overhead.reserve(500);
        for(std::size_t i=0;i<500;++i){const auto a=Clock::now();const auto b=Clock::now();overhead.push_back(elapsed(a,b));}
        std::size_t measured=0;for(const auto& profile:profiles)measured+=profile.samples.size();
        std::cout<<"{\"schema\":\"p03.core-attribution-probe.v1\",\"origin\":\"LocalFixture\",\"clock\":\"steady_clock\",\"unit\":\"nanoseconds\",\"clock_period_num\":"
            <<Clock::period::num<<",\"clock_period_den\":"<<Clock::period::den
            <<",\"measurement_model\":\"component_proxy_plus_state_copy\",\"component_proxy\":true,\"whole_step_control_included\":true,\"whole_step_control_is_calibration_only\":true,\"values_additive\":false,\"setup_included\":false,\"external_checks_included\":false,\"timer_overhead_subtracted\":false,\"nearest_rank_percentiles\":true,\"p999_supported\":false,\"passed\":true,\"warmup_per_profile\":"
            <<arguments.warmup<<",\"samples_per_profile\":"<<arguments.samples<<",\"profile_count\":"<<profiles.size()
            <<",\"measured_samples\":"<<measured<<",\"background_sizes\":[0,8,32,63],\"profiles\":[";
        bool first=true;for(const auto& profile:profiles){if(!first)std::cout<<',';first=false;write_profile(std::cout,profile);}
        std::cout<<"],\"timer_overhead\":{\"samples_ns\":";
        distribution(std::cout,overhead);std::cout<<"}}\n";return std::cout.good()?0:1;
    }catch(const std::exception& e){std::cerr<<"FAIL: core attribution probe: "<<e.what()<<'\n';return 1;}
}
