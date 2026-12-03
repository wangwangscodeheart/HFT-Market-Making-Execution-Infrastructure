#include "allocation_meter.hpp"
#include "../examples/demo_scenario.hpp"
#include "../examples/json_output.hpp"
#include <algorithm>
#include <array>
#include <charconv>
#include <iostream>
#include <string>
#include <system_error>
#include <vector>

namespace {
using namespace p03;
namespace allocation=p03::diagnostics::allocation;
using allocation::Counters;
enum class Operation {ReferenceMark,SubmitOrder,DuplicateTrade,RiskReject};
constexpr std::array<Operation,4> operations{Operation::ReferenceMark,Operation::SubmitOrder,
    Operation::DuplicateTrade,Operation::RiskReject};
constexpr std::array<std::size_t,4> background_counts{0,8,32,63};
struct Options {std::size_t warmup{5},samples{20};};
void require(bool condition,std::string_view message){if(!condition)throw std::logic_error(std::string(message));}
std::size_t argument(std::string_view text){
    if(text.empty() || !std::all_of(text.begin(),text.end(),[](char c){return c>='0' && c<='9';}))
        throw std::invalid_argument("positive decimal argument required");
    std::size_t value{};const auto parsed=std::from_chars(text.data(),text.data()+text.size(),value);
    if(parsed.ec!=std::errc{} || parsed.ptr!=text.data()+text.size() || value==0 || value>1000)
        throw std::invalid_argument("argument outside supported range");
    return value;
}
Options options(int argc,char** argv){
    Options result;bool have_warmup=false,have_samples=false;
    for(int i=1;i<argc;i+=2){
        if(i+1>=argc)throw std::invalid_argument("missing argument value");
        const std::string_view key=argv[i];
        if(key=="--warmup" && !have_warmup){result.warmup=argument(argv[i+1]);have_warmup=true;}
        else if(key=="--samples" && !have_samples){result.samples=argument(argv[i+1]);have_samples=true;}
        else throw std::invalid_argument("unknown or duplicate argument");
    }
    return result;
}
std::string_view name(Operation operation){
    switch(operation){
        case Operation::ReferenceMark:return "ReferenceMark";
        case Operation::SubmitOrder:return "SubmitOrder";
        case Operation::DuplicateTrade:return "DuplicateTrade";
        case Operation::RiskReject:return "RiskReject";
    }
    throw std::logic_error("unknown allocation profile");
}
Error expected_error(Operation operation){
    if(operation==Operation::DuplicateTrade)return Error::Duplicate;
    if(operation==Operation::RiskReject)return Error::QuantityRule;
    return Error::None;
}
bool expected_applied(Operation operation){return operation==Operation::ReferenceMark || operation==Operation::SubmitOrder;}
CoreConfig config(Operation operation){
    auto result=example::standard_filled_order().config;
    result.risk.max_mark_age=1000000;
    if(operation==Operation::RiskReject)result.risk.max_order=1;
    return result;
}
SubmitOrder request(const CoreConfig& c,std::string identity,Lots quantity=1){
    // Match the previously measured latency fixture, without changing its source.
    return {{c.anchor.account,c.contract.instrument,c.contract.day,Side::Buy,Offset::Open,499,quantity},
        {c.contract.day,9*3600+1,c.contract.day},ClientOrderId{"fixture.path-benchmark",std::move(identity)}};
}
TradeReport fill(const CoreConfig& c,OrderId id,std::string trade_id){
    return {{{c.anchor.account,c.contract.day,c.contract.exchange,std::string(economic_trade_scope(c.trade_evidence_mode)),std::move(trade_id)},
        id,c.contract.instrument,Side::Buy,Offset::Open,1,499},
        {EvidenceOrigin::LocalFixture,"fixture.path-benchmark.trades",1,{},false},Channel::Push};
}
void setup_step(CoreLoop& core,LogicalTime& at,const BusinessEvent& event){
    const auto result=core.step(event,at++);
    require(result.error==Error::None && result.applied,"allocation fixture setup failed");
}
OrderId submit(CoreLoop& core,LogicalTime& at,SubmitOrder input){
    const auto result=core.step(input,at++);
    require(result.error==Error::None && result.applied && result.order.has_value(),"allocation fixture submit failed");
    return *result.order;
}
struct Snapshot {
    std::size_t orders{},trades{},quarantine{};
    std::array<Lots,4> positions{},frozen{};
    Lots held{};Money funds{};
    std::vector<Lots> target_parts;
    bool operator==(const Snapshot&) const = default;
};
Snapshot snapshot(const CoreLoop& core,std::optional<OrderId> target){
    const auto& state=core.state();Snapshot result;
    result.orders=state.orders.size();result.trades=state.executions.records().size();result.quarantine=state.quarantine.size();
    result.positions=state.positions.booked();result.frozen=state.positions.frozen();result.funds=state.funds.view().local_required;
    for(const auto& [id,order]:state.orders){(void)id;result.held=checked_add(result.held,order.parts().held());}
    if(target){const auto p=state.orders.at(*target).parts();result.target_parts={p.booked,p.suspense,p.possible,p.released,p.unresolved};}
    return result;
}
Snapshot oracle(Operation operation,std::size_t background,bool filled,bool after){
    Snapshot result;const bool duplicate=operation==Operation::DuplicateTrade;
    result.orders=background+(duplicate?1U:0U)+(after && operation==Operation::SubmitOrder?1U:0U);
    result.trades=(filled?background:0U)+(duplicate?1U:0U);
    result.positions={static_cast<Lots>(result.trades),0,0,0};
    result.held=static_cast<Lots>(result.orders)-result.positions[0];
    result.funds=static_cast<Money>(result.orders)*102;
    if(duplicate)result.target_parts={1,0,0,0,0};
    else if(after && operation==Operation::SubmitOrder)result.target_parts={0,0,1,0,0};
    return result;
}
void check_state(const CoreLoop& core,const Snapshot& expected,std::optional<OrderId> target){
    require(core.invariant(),"allocation fixture invariant failed");
    require(snapshot(core,target)==expected,"allocation fixture differs from independent state oracle");
    const auto risk=core.risk_view();
    require(core.state().mode==CoreMode::Ready && !core.state().unknown_exposure &&
        risk.booked_net==expected.positions[0] && risk.min_net==expected.positions[0] &&
        risk.max_net==expected.positions[0]+expected.held && risk.gross_bound==expected.positions[0]+expected.held &&
        !risk.unknown && !risk.position_deficit && !risk.funds_deficit,"allocation fixture risk/mode differs");
    require(core.state().funds.resources().size()==expected.orders+1,"allocation resource count differs");
    for(const auto& [key,record]:core.state().executions.records()){
        (void)key;require(record.disposition==LedgerDisposition::Normal,"unexpected exception execution");
    }
    if(target){
        const auto& order=core.state().orders.at(*target);const auto& parts=expected.target_parts;
        const FundResource resource{order.reservation(),parts[2]*100,parts[0]*100,(parts[0]+parts[2])*2};
        require(core.state().funds.resources().at(order.reservation())==resource,"target funds transfer differs");
    }
}
BusinessEvent event(Operation operation,const CoreConfig& c,std::optional<OrderId> target){
    switch(operation){
        case Operation::ReferenceMark:return ReferenceMark{500};
        case Operation::SubmitOrder:return request(c,"target");
        case Operation::DuplicateTrade:return fill(c,target.value(),"target-fill");
        case Operation::RiskReject:return request(c,"risk-rejected",2);
    }
    throw std::logic_error("unknown allocation operation");
}
bool same(const Counters& a,const Counters& b){
    return a.allocation_calls==b.allocation_calls && a.allocated_bytes==b.allocated_bytes &&
        a.failed_calls==b.failed_calls && a.aligned_calls==b.aligned_calls && a.zero_size_calls==b.zero_size_calls &&
        a.deallocation_calls==b.deallocation_calls && a.overflow==b.overflow;
}
struct Observation {Snapshot before,after;Counters counters;std::string canonical;};
Observation observe(Operation operation,std::size_t background,bool filled,bool measured){
    const auto fixture=config(operation);CoreLoop core(fixture);LogicalTime at=0;
    setup_step(core,at,ReferenceMark{500});
    for(std::size_t n=0;n<background;++n){
        const auto id=submit(core,at,request(fixture,"background-"+std::to_string(n)));
        if(filled)setup_step(core,at,fill(fixture,id,"background-fill-"+std::to_string(n)));
    }
    std::optional<OrderId> target;
    if(operation==Operation::DuplicateTrade){
        target=submit(core,at,request(fixture,"target"));setup_step(core,at,fill(fixture,target.value(),"target-fill"));
    }
    const auto input=event(operation,fixture,target);
    const auto before=oracle(operation,background,filled,false);check_state(core,before,target);
    Counters counters;StepResult result;
    if(measured){
        allocation::Scope scope;require(scope.active(),"allocation scope unexpectedly nested");
        result=core.step(input,at);
        counters=scope.finish(); // End accounting before assertions, snapshots or output.
    }else result=core.step(input,at);
    require(result.error==expected_error(operation) && result.applied==expected_applied(operation) &&
        result.admission==InputAdmission::BusinessInput,"unexpected allocation-probe disposition");
    if(operation==Operation::SubmitOrder){require(result.order.has_value(),"missing allocation-probe order");target=result.order;}
    const auto after=oracle(operation,background,filled,true);check_state(core,after,target);
    require(!counters.overflow && counters.failed_calls==0,"allocation counter overflow or terminal allocation failure");
    return {before,after,counters,core.canonical_state()};
}
struct Profile {
    Operation operation;std::size_t background;bool filled;Snapshot before,after;
    std::vector<Counters> samples;bool stable{true};
};
Profile measure(Operation operation,std::size_t background,bool filled,const Options& arguments){
    // This control uses the same diagnostic replacement allocator with TLS disabled,
    // not a second production binary or a claim about every possible business input.
    const auto control=observe(operation,background,filled,false);
    Profile profile{operation,background,filled,control.before,control.after,{},true};profile.samples.reserve(arguments.samples);
    for(std::size_t iteration=0;iteration<arguments.warmup+arguments.samples;++iteration){
        const auto observed=observe(operation,background,filled,true);
        require(observed.before==control.before && observed.after==control.after && observed.canonical==control.canonical,
            "counted allocation scope changed the fixture's business result");
        if(iteration>=arguments.warmup){
            if(!profile.samples.empty() && !same(observed.counters,profile.samples.front()))profile.stable=false;
            profile.samples.push_back(observed.counters);
        }
    }
    return profile;
}
void write_counters(std::ostream& out,const Counters& counters){
    out<<"{\"allocation_calls\":"<<counters.allocation_calls<<",\"allocated_bytes\":"<<counters.allocated_bytes
        <<",\"failed_calls\":"<<counters.failed_calls<<",\"aligned_calls\":"<<counters.aligned_calls
        <<",\"zero_size_calls\":"<<counters.zero_size_calls<<",\"deallocation_calls\":"<<counters.deallocation_calls
        <<",\"overflow\":"<<(counters.overflow?"true":"false")<<'}';
}
void write_profile(std::ostream& out,const Profile& profile){
    out<<"{\"scenario\":";example::json_text(out,name(profile.operation));
    out<<",\"background_state\":";example::json_text(out,profile.filled?"filled":"unfilled");
    out<<",\"background_orders\":"<<profile.background<<",\"target_quantity\":"
        <<(profile.operation==Operation::ReferenceMark?0:profile.operation==Operation::RiskReject?2:1)
        <<",\"risk_max_order\":"<<(profile.operation==Operation::RiskReject?1:10)<<",\"rejection_kind\":";
    example::json_text(out,profile.operation==Operation::RiskReject?"configured_max_order":"none");
    out<<",\"error_name\":";example::json_text(out,error_name(expected_error(profile.operation)));
    out<<",\"applied\":"<<(expected_applied(profile.operation)?"true":"false")<<",\"admission\":\"BusinessInput\""
        <<",\"orders_before\":"<<profile.before.orders<<",\"orders_after\":"<<profile.after.orders
        <<",\"trades_before\":"<<profile.before.trades<<",\"trades_after\":"<<profile.after.trades
        <<",\"booked_lots_before\":"<<profile.before.positions[0]<<",\"booked_lots_after\":"<<profile.after.positions[0]
        <<",\"held_lots_before\":"<<profile.before.held<<",\"held_lots_after\":"<<profile.after.held
        <<",\"funds_before\":"<<profile.before.funds<<",\"funds_after\":"<<profile.after.funds
        <<",\"quarantine_before\":"<<profile.before.quarantine<<",\"quarantine_after\":"<<profile.after.quarantine
        <<",\"core_mode_after\":\"Ready\",\"unknown_after\":false,\"positions_after\":";
    example::json_numbers(out,profile.after.positions);out<<",\"frozen_positions\":";example::json_numbers(out,profile.after.frozen);
    out<<",\"target_parts_before\":";example::json_numbers(out,profile.before.target_parts);
    out<<",\"target_parts_after\":";example::json_numbers(out,profile.after.target_parts);
    out<<",\"checks_passed\":true,\"canonical_consistent\":true,\"unscoped_control_matches\":true,\"samples\":[";
    bool first=true;for(const auto& sample:profile.samples){if(!first)out<<',';first=false;write_counters(out,sample);}
    const auto allocations=std::minmax_element(profile.samples.begin(),profile.samples.end(),[](const auto& a,const auto& b){return a.allocation_calls<b.allocation_calls;});
    const auto bytes=std::minmax_element(profile.samples.begin(),profile.samples.end(),[](const auto& a,const auto& b){return a.allocated_bytes<b.allocated_bytes;});
    out<<"],\"min_allocation_calls\":"<<allocations.first->allocation_calls<<",\"max_allocation_calls\":"<<allocations.second->allocation_calls
        <<",\"min_allocated_bytes\":"<<bytes.first->allocated_bytes<<",\"max_allocated_bytes\":"<<bytes.second->allocated_bytes
        <<",\"stable_within_profile\":"<<(profile.stable?"true":"false")<<'}';
}
} // namespace

int main(int argc,char** argv){
    if(argc==2 && std::string_view(argv[1])=="--self-test")
        return allocation::run_allocation_meter_selftests(std::cout)?0:1;
    Options arguments;
    try{arguments=options(argc,argv);}catch(const std::exception& e){
        std::cerr<<"usage: executable [--warmup 1..1000] [--samples 1..1000] | --self-test: "<<e.what()<<'\n';return 2;
    }
    try{
        std::vector<Profile> profiles;profiles.reserve(20);
        for(const auto operation:operations)for(const auto count:background_counts)profiles.push_back(measure(operation,count,false,arguments));
        for(const auto count:background_counts)profiles.push_back(measure(Operation::ReferenceMark,count,true,arguments));
        std::cout<<"{\"schema\":\"p03.core-allocation-probe.v1\",\"origin\":\"LocalFixture\",\"measurement\":\"replaceable_cpp_allocation_calls\",\"measurement_scope\":\"current_thread_replaceable_cpp_new_delete\",\"latency_measured\":false,\"malloc_counted\":false,\"owner_thread_only\":true,\"replacement_allocators_executable_only\":true,\"setup_included\":false,\"external_checks_included\":false,\"output_included\":false,\"core_construction_included\":false,\"whole_step\":true,\"destruction_before_return_included\":true,\"requested_bytes_not_live_heap\":true,\"deallocations_not_leak_balance\":true,\"compiler_allocation_elision_possible\":true,\"control_mode\":\"same_probe_allocator_scope_disabled\",\"load_model\":\"fresh_local_fixture\",\"profile_count\":"
            <<profiles.size()<<",\"warmup_per_profile\":"<<arguments.warmup<<",\"samples_per_profile\":"<<arguments.samples
            <<",\"measured_steps\":"<<profiles.size()*arguments.samples<<",\"passed\":true,\"profiles\":[";
        bool first=true;for(const auto& profile:profiles){if(!first)std::cout<<',';first=false;write_profile(std::cout,profile);}
        std::cout<<"]}\n";return std::cout.good()?0:1;
    }catch(const std::exception& e){std::cerr<<"FAIL: core allocation probe: "<<e.what()<<'\n';return 1;}
}
