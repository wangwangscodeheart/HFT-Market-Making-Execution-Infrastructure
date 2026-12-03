#include "../examples/demo_scenario.hpp"
#include "../examples/json_output.hpp"
#include <algorithm>
#include <array>
#include <charconv>
#include <chrono>
#include <iostream>
#include <string>
#include <system_error>
#include <vector>

namespace {
using namespace p03;
using Clock=std::chrono::steady_clock;
enum class Operation {ReferenceMark,SubmitOrder,WorkingReport,UniqueTrade,DuplicateTrade,
    RequestCancel,ExactCancelTerminal,RiskReject,InvalidEvidence};
constexpr std::array<Operation,9> operations{Operation::ReferenceMark,Operation::SubmitOrder,
    Operation::WorkingReport,Operation::UniqueTrade,Operation::DuplicateTrade,Operation::RequestCancel,
    Operation::ExactCancelTerminal,Operation::RiskReject,Operation::InvalidEvidence};
constexpr std::array<std::size_t,4> background_counts{0,8,32,63};
struct Options {std::size_t warmup{20},samples{200};};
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
std::string_view name(Operation operation){
    switch(operation){
        case Operation::ReferenceMark:return "ReferenceMark";
        case Operation::SubmitOrder:return "SubmitOrder";
        case Operation::WorkingReport:return "WorkingReport";
        case Operation::UniqueTrade:return "UniqueTrade";
        case Operation::DuplicateTrade:return "DuplicateTrade";
        case Operation::RequestCancel:return "RequestCancel";
        case Operation::ExactCancelTerminal:return "ExactCancelTerminal";
        case Operation::RiskReject:return "RiskReject";
        case Operation::InvalidEvidence:return "InvalidEvidence";
    }
    throw std::logic_error("unknown operation");
}
bool dedicated_target(Operation operation){
    return operation!=Operation::ReferenceMark && operation!=Operation::SubmitOrder && operation!=Operation::RiskReject;
}
Error expected_error(Operation operation){
    if(operation==Operation::DuplicateTrade)return Error::Duplicate;
    if(operation==Operation::RiskReject)return Error::QuantityRule;
    if(operation==Operation::InvalidEvidence)return Error::InvalidInput;
    return Error::None;
}
bool expected_applied(Operation operation){return operation!=Operation::DuplicateTrade && operation!=Operation::RiskReject;}
InputAdmission expected_admission(Operation operation){
    return operation==Operation::InvalidEvidence?InputAdmission::RejectedEvidenceFact:InputAdmission::BusinessInput;
}
void require(bool condition,std::string_view message){if(!condition)throw std::logic_error(std::string(message));}
std::uint64_t elapsed(Clock::time_point begin,Clock::time_point end){
    const auto ns=std::chrono::duration_cast<std::chrono::nanoseconds>(end-begin).count();
    require(ns>=0,"steady clock moved backwards");return static_cast<std::uint64_t>(ns);
}
CoreConfig config(Operation operation){
    auto result=example::standard_filled_order().config;
    result.risk.max_mark_age=1000000;
    // Quantity 2 remains valid under contract max_lots=10. Only the configured
    // risk max_order rejects it, in apply() after the candidate copy.
    if(operation==Operation::RiskReject)result.risk.max_order=1;
    return result;
}
SubmitOrder request(const CoreConfig& c,std::string identity,Lots quantity=1){
    return {{c.anchor.account,c.contract.instrument,c.contract.day,Side::Buy,Offset::Open,499,quantity},
        {c.contract.day,9*3600+1,c.contract.day},ClientOrderId{"fixture.path-benchmark",std::move(identity)}};
}
EvidenceHeader header(const CoreConfig& c,OrderId id){
    return {id,c.anchor.account,c.contract.day,{EvidenceOrigin::LocalFixture,"fixture.path-benchmark.orders",1,{},false}};
}
TradeReport fill(const CoreConfig& c,OrderId id,std::string trade_id){
    return {{{c.anchor.account,c.contract.day,c.contract.exchange,std::string(economic_trade_scope(c.trade_evidence_mode)),std::move(trade_id)},
        id,c.contract.instrument,Side::Buy,Offset::Open,1,499},
        {EvidenceOrigin::LocalFixture,"fixture.path-benchmark.trades",1,{},false},Channel::Push};
}
OrderId submit(CoreLoop& core,LogicalTime& at,SubmitOrder input){
    const auto result=core.step(input,at++);
    require(result.error==Error::None && result.applied && result.order.has_value(),"fixture submit failed");
    return *result.order;
}
void setup_step(CoreLoop& core,LogicalTime& at,const BusinessEvent& event){
    const auto result=core.step(event,at++);require(result.error==Error::None && result.applied,"fixture setup step failed");
}
struct Snapshot {
    std::size_t orders{},trades{},quarantine{};
    std::array<Lots,4> positions{},frozen{};
    Lots held{};Money funds{};
    CoreMode mode{CoreMode::Ready};bool unknown{};
    std::vector<Lots> target_parts;
    bool operator==(const Snapshot&) const = default;
};
Snapshot snapshot(const CoreLoop& core,std::optional<OrderId> target){
    const auto& state=core.state();Snapshot result;
    result.orders=state.orders.size();result.trades=state.executions.records().size();result.quarantine=state.quarantine.size();
    result.positions=state.positions.booked();result.frozen=state.positions.frozen();
    for(const auto& [id,order]:state.orders){(void)id;result.held=checked_add(result.held,order.parts().held());}
    result.funds=state.funds.view().local_required;result.mode=state.mode;result.unknown=state.unknown_exposure;
    if(target){const auto parts=state.orders.at(*target).parts();result.target_parts={parts.booked,parts.suspense,parts.possible,parts.released,parts.unresolved};}
    return result;
}
Snapshot oracle(Operation operation,std::size_t background,bool filled,bool after){
    Snapshot result;const bool target=dedicated_target(operation);
    result.orders=background+(target?1U:0U)+(after && operation==Operation::SubmitOrder?1U:0U);
    result.trades=(filled?background:0U)+(operation==Operation::DuplicateTrade?1U:0U)+(after && operation==Operation::UniqueTrade?1U:0U);
    result.positions={static_cast<Lots>(result.trades),0,0,0};
    const Lots released=after && operation==Operation::ExactCancelTerminal?1:0;
    result.held=static_cast<Lots>(result.orders)-result.positions[0]-released;
    result.funds=static_cast<Money>(result.orders)*102-released*102;
    if(after && operation==Operation::InvalidEvidence){result.quarantine=1;result.mode=CoreMode::ConflictHalted;result.unknown=true;}
    if(target || (after && operation==Operation::SubmitOrder)){
        if(operation==Operation::DuplicateTrade || (after && operation==Operation::UniqueTrade))result.target_parts={1,0,0,0,0};
        else if(after && operation==Operation::ExactCancelTerminal)result.target_parts={0,0,0,1,0};
        else result.target_parts={0,0,1,0,0};
    }
    return result;
}
void check_state(const CoreLoop& core,const Snapshot& expected,std::optional<OrderId> target){
    require(core.invariant(),"external business invariant failed");
    require(snapshot(core,target)==expected,"fixture state differs from independent count/resource oracle");
    const auto risk=core.risk_view();
    require(risk.booked_net==expected.positions[0] && risk.min_net==expected.positions[0] &&
        risk.max_net==expected.positions[0]+expected.held && risk.gross_bound==expected.positions[0]+expected.held &&
        risk.unknown==expected.unknown && !risk.position_deficit && !risk.funds_deficit,"risk view differs from oracle");
    require(core.state().funds.resources().size()==expected.orders+1,"unexpected resource cardinality");
    for(const auto& [key,record]:core.state().executions.records()){
        (void)key;require(record.disposition==LedgerDisposition::Normal,"unexpected exception execution");
    }
    if(target){
        const auto& order=core.state().orders.at(*target);
        const auto& parts=expected.target_parts;
        const FundResource resource{order.reservation(),parts[2]*100,parts[0]*100,(parts[0]+parts[2])*2};
        require(core.state().funds.resources().at(order.reservation())==resource,"target resource transfer differs");
    }
}
BusinessEvent event(Operation operation,const CoreConfig& c,std::optional<OrderId> target){
    switch(operation){
        case Operation::ReferenceMark:return ReferenceMark{500};
        case Operation::SubmitOrder:return request(c,"target");
        case Operation::RiskReject:return request(c,"risk-rejected",2);
        case Operation::WorkingReport:return WorkingReport{header(c,target.value())};
        case Operation::UniqueTrade:
        case Operation::DuplicateTrade:return fill(c,target.value(),"target-fill");
        case Operation::RequestCancel:return RequestCancel{target.value()};
        case Operation::ExactCancelTerminal:return TerminalReport{header(c,target.value()),{TerminalKind::Canceled,0}};
        case Operation::InvalidEvidence:return CumulativeReport{header(c,target.value()),-1};
    }
    throw std::logic_error("unknown operation");
}
struct Profile {
    Operation operation;std::size_t background;bool filled;
    Snapshot before,after;std::vector<std::uint64_t> samples;
};
Profile measure(Operation operation,std::size_t background,bool filled,const Options& arguments){
    Profile profile{operation,background,filled,{},{},{}};profile.samples.reserve(arguments.samples);
    std::string canonical;
    for(std::size_t iteration=0;iteration<arguments.warmup+arguments.samples;++iteration){
        const auto fixture=config(operation);CoreLoop core(fixture);LogicalTime at=0;
        setup_step(core,at,ReferenceMark{500});
        for(std::size_t n=0;n<background;++n){
            const auto id=submit(core,at,request(fixture,"background-"+std::to_string(n)));
            if(filled)setup_step(core,at,fill(fixture,id,"background-fill-"+std::to_string(n)));
        }
        std::optional<OrderId> target;
        if(dedicated_target(operation))target=submit(core,at,request(fixture,"target"));
        if(operation==Operation::DuplicateTrade)setup_step(core,at,fill(fixture,target.value(),"target-fill"));
        const auto input=event(operation,fixture,target); // Payload construction is not timed.
        const auto before=oracle(operation,background,filled,false);check_state(core,before,target);
        const auto now=at;
        const auto begin=Clock::now();const auto result=core.step(input,now);const auto end=Clock::now();
        require(result.error==expected_error(operation) && result.applied==expected_applied(operation) &&
            result.admission==expected_admission(operation),"unexpected measured step disposition");
        if(operation==Operation::SubmitOrder){require(result.order.has_value(),"missing measured order");target=result.order;}
        if(operation==Operation::RequestCancel){
            require(result.cancel.has_value() && core.state().orders.at(target.value()).cancel()==CancelState::Requested,"missing cancel action");
        }
        const auto after=oracle(operation,background,filled,true);check_state(core,after,target);
        if(operation==Operation::WorkingReport)require(core.state().orders.at(target.value()).execution()==ExecutionState::Working,"working evidence not applied");
        if(operation==Operation::ExactCancelTerminal)require(core.state().orders.at(target.value()).execution()==ExecutionState::Canceled,"exact cancel not terminal");
        if(operation==Operation::InvalidEvidence)require(core.state().orders.at(target.value()).consistency()==Consistency::Conflict,"invalid evidence not quarantined");
        const auto state=core.canonical_state();
        if(iteration==0){canonical=state;profile.before=before;profile.after=after;}
        else require(state==canonical,"canonical result changed across fresh fixtures");
        if(iteration>=arguments.warmup)profile.samples.push_back(elapsed(begin,end));
    }
    return profile;
}
void distribution(std::ostream& out,const std::vector<std::uint64_t>& raw){
    require(!raw.empty(),"empty latency sample set");example::json_numbers(out,raw);
    auto sorted=raw;std::sort(sorted.begin(),sorted.end());
    const auto rank=[&](std::size_t numerator,std::size_t denominator){return sorted.at((sorted.size()*numerator+denominator-1)/denominator-1);};
    out<<",\"min_ns\":"<<sorted.front()<<",\"p50_ns\":"<<rank(50,100)<<",\"p95_ns\":"<<rank(95,100)
        <<",\"p99_ns\":"<<rank(99,100)<<",\"p999_ns\":"<<rank(999,1000)<<",\"max_ns\":"<<sorted.back()<<",\"p999_supported\":false";
}
void write_profile(std::ostream& out,const Profile& p){
    out<<"{\"scenario\":";example::json_text(out,name(p.operation));out<<",\"background_state\":";
    example::json_text(out,p.filled?"filled":"unfilled");
    out<<",\"background_orders\":"<<p.background<<",\"target_quantity\":"<<(p.operation==Operation::ReferenceMark?0:p.operation==Operation::RiskReject?2:1)
        <<",\"risk_max_order\":"<<(p.operation==Operation::RiskReject?1:10)<<",\"rejection_kind\":";
    example::json_text(out,p.operation==Operation::RiskReject?"configured_max_order":"none");
    out<<",\"error_name\":";example::json_text(out,error_name(expected_error(p.operation)));
    out<<",\"applied\":"<<(expected_applied(p.operation)?"true":"false")<<",\"admission\":";
    example::json_text(out,admission_name(expected_admission(p.operation)));
    out<<",\"orders_before\":"<<p.before.orders<<",\"orders_after\":"<<p.after.orders
        <<",\"trades_before\":"<<p.before.trades<<",\"trades_after\":"<<p.after.trades
        <<",\"booked_lots_before\":"<<p.before.positions[0]<<",\"booked_lots_after\":"<<p.after.positions[0]
        <<",\"held_lots_before\":"<<p.before.held<<",\"held_lots_after\":"<<p.after.held
        <<",\"funds_before\":"<<p.before.funds<<",\"funds_after\":"<<p.after.funds
        <<",\"quarantine_before\":"<<p.before.quarantine<<",\"quarantine_after\":"<<p.after.quarantine
        <<",\"core_mode_after\":";example::json_text(out,p.after.mode==CoreMode::Ready?"Ready":"ConflictHalted");
    out<<",\"unknown_after\":"<<(p.after.unknown?"true":"false")<<",\"positions_after\":";example::json_numbers(out,p.after.positions);
    out<<",\"frozen_positions\":";example::json_numbers(out,p.after.frozen);
    out<<",\"target_parts_before\":";example::json_numbers(out,p.before.target_parts);
    out<<",\"target_parts_after\":";example::json_numbers(out,p.after.target_parts);
    out<<",\"checks_passed\":true,\"canonical_consistent\":true,\"samples_ns\":";distribution(out,p.samples);out<<'}';
}
} // namespace

int main(int argc,char** argv){
    Options arguments;
    try{arguments=options(argc,argv);}catch(const std::exception& e){
        std::cerr<<"usage: executable [--warmup 1..1000] [--samples 1..10000]: "<<e.what()<<'\n';return 2;
    }
    try{
        std::vector<Profile> profiles;profiles.reserve(40);
        for(const auto operation:operations)for(const auto count:background_counts)profiles.push_back(measure(operation,count,false,arguments));
        for(const auto count:background_counts)profiles.push_back(measure(Operation::ReferenceMark,count,true,arguments));
        std::vector<std::uint64_t> overhead;overhead.reserve(500);
        for(std::size_t i=0;i<500;++i){const auto a=Clock::now();const auto b=Clock::now();overhead.push_back(elapsed(a,b));}
        std::cout<<"{\"schema\":\"p03.core-path-benchmark.v1\",\"origin\":\"LocalFixture\",\"clock\":\"steady_clock\",\"unit\":\"nanoseconds\",\"clock_period_num\":"
            <<Clock::period::num<<",\"clock_period_den\":"<<Clock::period::den
            <<",\"whole_step\":true,\"setup_included\":false,\"external_checks_included\":false,\"internal_copy_validation_allocation_included\":true,\"destruction_before_return_included\":true,\"gateway_included\":false,\"journal_included\":false,\"single_thread\":true,\"load_model\":\"closed_loop_fresh_fixture\",\"nearest_rank_percentiles\":true,\"timer_overhead_subtracted\":false,\"p999_supported\":false,\"warmup_per_profile\":"
            <<arguments.warmup<<",\"samples_per_profile\":"<<arguments.samples<<",\"measured_steps\":"<<profiles.size()*arguments.samples
            <<",\"profile_count\":"<<profiles.size()<<",\"passed\":true,\"timer_overhead\":{\"samples_ns\":";
        distribution(std::cout,overhead);std::cout<<"},\"profiles\":[";
        bool first=true;for(const auto& profile:profiles){if(!first)std::cout<<',';first=false;write_profile(std::cout,profile);}
        std::cout<<"]}\n";return std::cout.good()?0:1;
    }catch(const std::exception& e){std::cerr<<"FAIL: core path benchmark: "<<e.what()<<'\n';return 1;}
}
