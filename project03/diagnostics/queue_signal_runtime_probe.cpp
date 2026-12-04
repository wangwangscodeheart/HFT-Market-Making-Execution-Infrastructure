#include "../examples/demo_scenario.hpp"
#include "../examples/json_output.hpp"
#include "../examples/local_sim_scenario.hpp"
#include "p03/bounded_queue.hpp"
#include "p03/local_runtime_runner.hpp"
#include "p03/work_signal.hpp"
#include <algorithm>
#include <array>
#include <charconv>
#include <chrono>
#include <future>
#include <iostream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>

namespace {
using namespace p03;
using Clock=std::chrono::steady_clock;
struct Options {std::size_t samples{500};};
std::size_t argument(std::string_view text,std::size_t maximum){
    if(text.empty() || !std::all_of(text.begin(),text.end(),[](char c){return c>='0' && c<='9';}))
        throw std::invalid_argument("positive decimal argument required");
    std::size_t value{};const auto parsed=std::from_chars(text.data(),text.data()+text.size(),value);
    if(parsed.ec!=std::errc{} || parsed.ptr!=text.data()+text.size() || value==0 || value>maximum)
        throw std::invalid_argument("argument outside supported range");
    return value;
}
Options options(int argc,char** argv){
    Options result;bool have_samples=false;
    for(int i=1;i<argc;i+=2){
        if(i+1>=argc)throw std::invalid_argument("missing argument value");
        const std::string_view key=argv[i];
        if(key=="--samples" && !have_samples){result.samples=argument(argv[i+1],5000);have_samples=true;}
        else throw std::invalid_argument("unknown or duplicate argument");
    }
    return result;
}
void require(bool condition,std::string_view message){if(!condition)throw std::logic_error(std::string(message));}
std::uint64_t elapsed(Clock::time_point begin,Clock::time_point end){
    const auto ns=std::chrono::duration_cast<std::chrono::nanoseconds>(end-begin).count();
    require(ns>=0,"steady clock moved backwards");return static_cast<std::uint64_t>(ns);
}
Clock::time_point deadline(){return Clock::now()+std::chrono::seconds(5);}
template<class Predicate>
bool wait_until(Predicate predicate,Clock::time_point until){
    while(Clock::now()<until){if(predicate())return true;std::this_thread::yield();}
    return false;
}
struct Item {std::size_t producer{};std::uint64_t sequence{};Clock::time_point enqueued{};};
struct Profile {
    std::string component,scenario,metric,measurement_kind,thread_roles,completion,derivation;
    std::size_t capacity{},operations{},producer_threads{},consumer_threads{};
    std::size_t high_water{},final_size{};
    bool closed{},fifo_ok{},checks_passed{true};
    std::vector<std::uint64_t> samples;
};
Profile& add_profile(std::vector<Profile>& out,std::string component,std::string scenario,std::string metric,
    std::string measurement_kind,std::string thread_roles,std::string completion,std::string derivation={}){
    out.push_back(Profile{std::move(component),std::move(scenario),std::move(metric),std::move(measurement_kind),
        std::move(thread_roles),std::move(completion),std::move(derivation),0,0,0,0,0,0,true,true,true,{}});
    return out.back();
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
    out<<",\"scenario\":";example::json_text(out,p.scenario);
    out<<",\"metric\":";example::json_text(out,p.metric);
    out<<",\"measurement_kind\":";example::json_text(out,p.measurement_kind);
    out<<",\"thread_roles\":";example::json_text(out,p.thread_roles);
    out<<",\"completion\":";example::json_text(out,p.completion);
    out<<",\"derivation\":";example::json_text(out,p.derivation);
    out<<",\"capacity\":"<<p.capacity<<",\"operations\":"<<p.operations
        <<",\"producer_threads\":"<<p.producer_threads<<",\"consumer_threads\":"<<p.consumer_threads
        <<",\"high_water\":"<<p.high_water<<",\"final_size\":"<<p.final_size
        <<",\"closed\":"<<(p.closed?"true":"false")<<",\"fifo_ok\":"<<(p.fifo_ok?"true":"false")
        <<",\"checks_passed\":"<<(p.checks_passed?"true":"false")<<",\"samples_ns\":";
    distribution(out,p.samples);out<<'}';
}
void set_queue_state(Profile& p,const QueueSnapshot& snapshot){
    p.high_water=snapshot.high_water;p.final_size=snapshot.size;p.closed=snapshot.closed;
}

void queue_1p1c(std::size_t samples,std::vector<Profile>& out){
    const std::size_t operations=samples*4;
    BoundedQueue<Item> queue(64);
    std::vector<std::uint64_t> enqueue,dequeue,residence;
    enqueue.reserve(operations);dequeue.reserve(operations);residence.reserve(operations);
    auto producer=std::async(std::launch::async,[&]{
        try{
            for(std::size_t i=0;i<operations;++i){
                Item item{0,i,Clock::now()};
                const auto begin=Clock::now();const auto result=queue.push_until(std::move(item),deadline());const auto end=Clock::now();
                require(result==QueueResult::Success,"1p1c producer timeout or close");
                enqueue.push_back(elapsed(begin,end));
            }
            queue.close();
        }catch(...){queue.close();throw;}
        return true;
    });
    auto consumer=std::async(std::launch::async,[&]{
        try{
            for(std::size_t i=0;i<operations;++i){
                const auto begin=Clock::now();auto result=queue.pop_until(deadline());const auto end=Clock::now();
                require(result.result==QueueResult::Success && result.value,"1p1c consumer timeout or close");
                require(result.value->sequence==i,"1p1c FIFO violation");
                dequeue.push_back(elapsed(begin,end));residence.push_back(elapsed(result.value->enqueued,end));
            }
        }catch(...){queue.close();throw;}
        return true;
    });
    try{producer.get();consumer.get();}catch(...){queue.close();throw;}
    const auto snapshot=queue.snapshot();
    require(snapshot.closed && snapshot.size==0 && snapshot.high_water<=64,"1p1c queue did not drain/close");
    {
        auto& p=add_profile(out,"queue","1p1c","enqueue","direct","1 producer thread; 1 consumer thread",
            "producer pushed N; consumer popped N; queue closed and empty; no timeout");
        p.capacity=64;p.operations=operations;p.producer_threads=1;p.consumer_threads=1;set_queue_state(p,snapshot);
        p.samples=std::move(enqueue);
    }
    {
        auto& p=add_profile(out,"queue","1p1c","dequeue","direct","1 producer thread; 1 consumer thread",
            "producer pushed N; consumer popped N; queue closed and empty; no timeout");
        p.capacity=64;p.operations=operations;p.producer_threads=1;p.consumer_threads=1;set_queue_state(p,snapshot);
        p.samples=std::move(dequeue);
    }
    {
        auto& p=add_profile(out,"queue","1p1c","residence","direct","1 producer thread; 1 consumer thread",
            "producer timestamp before push; consumer timestamp after pop; FIFO checked; queue closed and empty");
        p.capacity=64;p.operations=operations;p.producer_threads=1;p.consumer_threads=1;set_queue_state(p,snapshot);
        p.samples=std::move(residence);
    }
}

void queue_2p1c(std::size_t samples,std::vector<Profile>& out){
    const std::size_t per_producer=samples*2;
    const std::size_t operations=per_producer*2;
    BoundedQueue<Item> queue(64);
    std::vector<std::uint64_t> enqueue0,enqueue1,dequeue,residence;
    enqueue0.reserve(per_producer);enqueue1.reserve(per_producer);dequeue.reserve(operations);residence.reserve(operations);
    auto producer=[&](std::size_t id,std::vector<std::uint64_t>& sink){
        try{
            for(std::size_t i=0;i<per_producer;++i){
                Item item{id,i,Clock::now()};
                const auto begin=Clock::now();const auto result=queue.push_until(std::move(item),deadline());const auto end=Clock::now();
                require(result==QueueResult::Success,"2p1c producer timeout or close");
                sink.push_back(elapsed(begin,end));
            }
        }catch(...){queue.close();throw;}
        return true;
    };
    auto first=std::async(std::launch::async,producer,std::size_t{0},std::ref(enqueue0));
    auto second=std::async(std::launch::async,producer,std::size_t{1},std::ref(enqueue1));
    auto consumer=std::async(std::launch::async,[&]{
        try{
            std::array<std::size_t,2> next{};
            for(std::size_t i=0;i<operations;++i){
                const auto begin=Clock::now();auto result=queue.pop_until(deadline());const auto end=Clock::now();
                require(result.result==QueueResult::Success && result.value,"2p1c consumer timeout or close");
                require(result.value->producer<2 && result.value->sequence==next[result.value->producer]++,
                    "2p1c per-producer FIFO violation");
                dequeue.push_back(elapsed(begin,end));residence.push_back(elapsed(result.value->enqueued,end));
            }
        }catch(...){queue.close();throw;}
        return true;
    });
    try{first.get();second.get();consumer.get();}catch(...){queue.close();throw;}
    queue.close();const auto snapshot=queue.snapshot();
    require(snapshot.size==0 && snapshot.high_water<=64,"2p1c queue did not drain/close");
    std::vector<std::uint64_t> enqueue;
    enqueue.reserve(operations);enqueue.insert(enqueue.end(),enqueue0.begin(),enqueue0.end());
    enqueue.insert(enqueue.end(),enqueue1.begin(),enqueue1.end());
    {
        auto& p=add_profile(out,"queue","2p1c","enqueue","direct","2 producer threads; 1 consumer thread",
            "each producer pushed per-producer N; consumer popped 2N; per-producer FIFO checked; queue closed and empty");
        p.capacity=64;p.operations=operations;p.producer_threads=2;p.consumer_threads=1;set_queue_state(p,snapshot);
        p.samples=std::move(enqueue);
    }
    {
        auto& p=add_profile(out,"queue","2p1c","dequeue","direct","2 producer threads; 1 consumer thread",
            "each producer pushed per-producer N; consumer popped 2N; per-producer FIFO checked; queue closed and empty");
        p.capacity=64;p.operations=operations;p.producer_threads=2;p.consumer_threads=1;set_queue_state(p,snapshot);
        p.samples=std::move(dequeue);
    }
    {
        auto& p=add_profile(out,"queue","2p1c","residence","direct","2 producer threads; 1 consumer thread",
            "producer timestamp before push; consumer timestamp after pop; per-producer FIFO checked");
        p.capacity=64;p.operations=operations;p.producer_threads=2;p.consumer_threads=1;set_queue_state(p,snapshot);
        p.samples=std::move(residence);
    }
}

void queue_full(std::size_t samples,std::vector<Profile>& out){
    BoundedQueue<Item> queue(8);std::vector<std::uint64_t> rejected;rejected.reserve(samples);
    for(std::size_t cycle=0;cycle<samples;++cycle){
        for(std::size_t i=0;i<8;++i)require(queue.try_push(Item{0,i,Clock::now()})==QueueResult::Success,"full fill failed");
        Item extra{0,8,Clock::now()};
        const auto begin=Clock::now();const auto result=queue.try_push(std::move(extra));const auto end=Clock::now();
        require(result==QueueResult::Full && extra.sequence==8,"full queue did not preserve rejected message");
        rejected.push_back(elapsed(begin,end));
        for(std::size_t i=0;i<8;++i){const auto popped=queue.try_pop();require(popped.result==QueueResult::Success && popped.value->sequence==i,"full drain failed");}
    }
    require(queue.snapshot().size==0,"full queue did not drain");
    queue.close();const auto snapshot=queue.snapshot();
    auto& p=add_profile(out,"queue","full","reject","direct","single test thread; sequential producer and consumer roles",
        "one full queue and one preserved rejection per cycle; queue drained and closed; no timeout");
    p.capacity=8;p.operations=samples;p.producer_threads=0;p.consumer_threads=0;set_queue_state(p,snapshot);p.samples=std::move(rejected);
}

void queue_timeout(std::size_t samples,std::vector<Profile>& out){
    BoundedQueue<Item> queue(1);std::vector<std::uint64_t> pop_timeout,push_timeout;
    pop_timeout.reserve(samples);push_timeout.reserve(samples);std::size_t high_water=0;
    for(std::size_t i=0;i<samples;++i){
        const auto until=Clock::now()+std::chrono::milliseconds(1);
        const auto begin=Clock::now();const auto result=queue.pop_until(until);const auto end=Clock::now();
        require(result.result==QueueResult::Timeout,"empty pop did not time out");pop_timeout.push_back(elapsed(begin,end));
        high_water=std::max(high_water,queue.snapshot().high_water);
    }
    for(std::size_t i=0;i<samples;++i){
        require(queue.try_push(Item{0,i,Clock::now()})==QueueResult::Success,"timeout fill failed");
        Item extra{0,i+1,Clock::now()};const auto until=Clock::now()+std::chrono::milliseconds(1);
        const auto begin=Clock::now();const auto result=queue.push_until(std::move(extra),until);const auto end=Clock::now();
        require(result==QueueResult::Timeout && extra.sequence==i+1,"full push did not time out/preserve message");
        push_timeout.push_back(elapsed(begin,end));
        high_water=std::max(high_water,queue.snapshot().high_water);
        require(queue.try_pop().result==QueueResult::Success,"timeout drain failed");
    }
    queue.close();
    {
        auto& p=add_profile(out,"queue","timeout","empty_pop","direct","single test thread",
            "N empty pop_until deadlines; each returned Timeout; queue closed; no message consumed");
        p.capacity=1;p.operations=samples;p.producer_threads=0;p.consumer_threads=0;p.high_water=high_water;p.final_size=0;p.closed=true;p.samples=std::move(pop_timeout);
    }
    {
        auto& p=add_profile(out,"queue","timeout","full_push","direct","single test thread",
            "N full push_until deadlines; each returned Timeout and preserved the rejected message; queue drained and closed");
        p.capacity=1;p.operations=samples;p.producer_threads=0;p.consumer_threads=0;p.high_water=high_water;p.final_size=0;p.closed=true;p.samples=std::move(push_timeout);
    }
}

void queue_close(std::size_t samples,std::vector<Profile>& out){
    std::vector<std::uint64_t> close_call,drain;close_call.reserve(samples);drain.reserve(samples);std::size_t high_water=0;
    for(std::size_t cycle=0;cycle<samples;++cycle){
        BoundedQueue<Item> queue(8);
        for(std::size_t i=0;i<8;++i)require(queue.try_push(Item{0,i,Clock::now()})==QueueResult::Success,"close fill failed");
        high_water=std::max(high_water,queue.snapshot().high_water);
        const auto close_begin=Clock::now();queue.close();const auto close_end=Clock::now();close_call.push_back(elapsed(close_begin,close_end));
        const auto drain_begin=Clock::now();
        for(std::size_t i=0;i<8;++i){const auto popped=queue.try_pop();require(popped.result==QueueResult::Success && popped.value->sequence==i,"close drain failed");}
        const auto drain_end=Clock::now();drain.push_back(elapsed(drain_begin,drain_end));
        Item extra{0,8,Clock::now()};require(queue.try_push(std::move(extra))==QueueResult::Closed,"closed push was accepted");
        require(queue.try_pop().result==QueueResult::Closed,"closed empty pop was not Closed");
    }
    {
        auto& p=add_profile(out,"queue","close","call","direct","single test thread",
            "N filled queues closed; close returned; accepted messages drained; later push/pop returned Closed");
        p.capacity=8;p.operations=samples;p.producer_threads=0;p.consumer_threads=0;p.high_water=high_water;p.final_size=0;p.closed=true;p.samples=std::move(close_call);
    }
    {
        auto& p=add_profile(out,"queue","close","drain","direct","single test thread",
            "N filled queues closed; close returned; accepted messages drained; later push/pop returned Closed");
        p.capacity=8;p.operations=samples;p.producer_threads=0;p.consumer_threads=0;p.high_water=high_water;p.final_size=0;p.closed=true;p.samples=std::move(drain);
    }
}

void queue_wait(std::size_t samples,std::vector<Profile>& out){
    std::vector<std::uint64_t> pop_samples,wake_samples;pop_samples.reserve(samples);wake_samples.reserve(samples);std::size_t high_water=0;
    for(std::size_t cycle=0;cycle<samples;++cycle){
        BoundedQueue<Item> queue(1);
        auto consumer=std::async(std::launch::async,[&]{
            const auto begin=Clock::now();auto result=queue.pop_until(deadline());const auto end=Clock::now();
            require(result.result==QueueResult::Success && result.value,"waiting consumer failed");return std::pair{elapsed(begin,end),end};
        });
        if(!wait_until([&]{return queue.snapshot().waiting_pop==1;},deadline())){
            queue.close();try{consumer.get();}catch(...){}throw std::logic_error("consumer did not wait");
        }
        const auto push_begin=Clock::now();require(queue.try_push(Item{0,0,Clock::now()})==QueueResult::Success,"wait producer push failed");
        high_water=std::max(high_water,queue.snapshot().high_water);
        const auto result=consumer.get();queue.close();
        pop_samples.push_back(result.first);wake_samples.push_back(elapsed(push_begin,result.second));
    }
    {
        auto& p=add_profile(out,"queue","wait","pop","direct","1 waiting consumer thread; 1 producer thread",
            "consumer blocked on empty queue; producer push woke it; no timeout; queue closed and empty");
        p.capacity=1;p.operations=samples;p.producer_threads=1;p.consumer_threads=1;p.high_water=high_water;p.final_size=0;p.closed=true;p.samples=std::move(pop_samples);
    }
    {
        auto& p=add_profile(out,"queue","wait","wake_to_pop","direct","1 waiting consumer thread; 1 producer thread",
            "consumer blocked on empty queue; producer push woke it; timestamp from push begin to consumer pop return");
        p.capacity=1;p.operations=samples;p.producer_threads=1;p.consumer_threads=1;p.high_water=high_water;p.final_size=0;p.closed=true;p.samples=std::move(wake_samples);
    }
}

void signal_profiles(std::size_t samples,std::vector<Profile>& out){
    std::vector<std::uint64_t> notify_wake,close_wake,immediate,close_call;
    notify_wake.reserve(samples);close_wake.reserve(samples);immediate.reserve(samples);close_call.reserve(samples);
    for(std::size_t cycle=0;cycle<samples;++cycle){
        WorkSignal signal;auto consumer=std::async(std::launch::async,[&]{return signal.wait();});
        if(!wait_until([&]{return signal.snapshot().waiting;},deadline())){
            signal.close();try{consumer.get();}catch(...){}throw std::logic_error("WorkSignal did not wait");
        }
        const auto begin=Clock::now();require(signal.notify(),"WorkSignal notify failed");
        const auto result=consumer.get();const auto end=Clock::now();signal.close();
        require(result,"WorkSignal notify did not wake consumer");notify_wake.push_back(elapsed(begin,end));
    }
    for(std::size_t cycle=0;cycle<samples;++cycle){
        WorkSignal signal;auto consumer=std::async(std::launch::async,[&]{return signal.wait();});
        if(!wait_until([&]{return signal.snapshot().waiting;},deadline())){
            signal.close();try{consumer.get();}catch(...){}throw std::logic_error("WorkSignal did not wait");
        }
        const auto begin=Clock::now();signal.close();const auto result=consumer.get();const auto end=Clock::now();
        require(!result,"WorkSignal close wake reported true");close_wake.push_back(elapsed(begin,end));
    }
    for(std::size_t cycle=0;cycle<samples;++cycle){
        WorkSignal signal;require(signal.notify(),"WorkSignal pre-notify failed");
        const auto begin=Clock::now();const auto result=signal.wait();const auto end=Clock::now();
        require(result,"WorkSignal retained notification was lost");immediate.push_back(elapsed(begin,end));signal.close();
    }
    for(std::size_t cycle=0;cycle<samples;++cycle){
        WorkSignal signal;const auto begin=Clock::now();signal.close();const auto end=Clock::now();
        close_call.push_back(elapsed(begin,end));require(!signal.wait(),"closed WorkSignal wait returned true");require(!signal.notify(),"closed WorkSignal notify returned true");
    }
    {
        auto& p=add_profile(out,"waitsignal","notify","wake","direct","1 waiter thread; 1 notifying thread",
            "waiter blocked; notify returned true; waiter returned true; signal closed");
        p.operations=samples;p.producer_threads=1;p.consumer_threads=1;p.closed=true;p.samples=std::move(notify_wake);
    }
    {
        auto& p=add_profile(out,"waitsignal","close","no_notification_wake","direct","1 waiter thread; 1 closing thread",
            "waiter blocked; no notify; close woke it; wait returned false; signal remains closed");
        p.operations=samples;p.producer_threads=1;p.consumer_threads=1;p.closed=true;p.samples=std::move(close_wake);
    }
    {
        auto& p=add_profile(out,"waitsignal","notify","immediate_wait","direct","single test thread",
            "notify before wait; wait returned immediately true; signal closed");
        p.operations=samples;p.producer_threads=0;p.consumer_threads=0;p.closed=true;p.samples=std::move(immediate);
    }
    {
        auto& p=add_profile(out,"waitsignal","close","call","direct","single test thread",
            "close with no waiter; later wait/notify returned false; signal remains closed");
        p.operations=samples;p.producer_threads=0;p.consumer_threads=0;p.closed=true;p.samples=std::move(close_call);
    }
}

LocalRuntimeConfig runtime_config(){
    auto core=example::standard_filled_order().config;
    core.trade_evidence_mode=TradeEvidenceMode::Simulator;
    return {core,{example::simulator_config(core)}};
}
SubmitOrder runtime_order(const LocalRuntimeRunner& run){
    const auto& core=run.core();
    return {{core.scope().account,core.scope().contract.instrument,core.scope().day,Side::Buy,Offset::Open,499,1},
        {core.scope().day,9*3600+60,core.scope().day},{},core.config().strategy};
}
Clock::time_point wait_pending(LocalRuntimeRunner& run){
    const auto until=deadline();
    while(Clock::now()<until){
        if(run.pending_outcomes()!=0)return Clock::now();
        std::this_thread::yield();
    }
    throw std::logic_error("runtime outcome wait timed out");
}
void runtime_profiles(std::size_t samples,std::vector<Profile>& out){
    std::vector<std::uint64_t> start_step,submit_step,accept_ready,accept_post,accept_pump,accept_roundtrip;
    std::vector<std::uint64_t> fill_step,fill_ready,fill_post,fill_pump,fill_roundtrip,finish_step;
    for(auto* values:{&start_step,&submit_step,&accept_ready,&accept_post,&accept_pump,&accept_roundtrip,
        &fill_step,&fill_ready,&fill_post,&fill_pump,&fill_roundtrip,&finish_step})values->reserve(samples);
    for(std::size_t cycle=0;cycle<samples;++cycle){
        const auto c=runtime_config();LocalRuntimeRunner run(c);
        require(run.step(ReferenceMark{500},0)==Error::None,"runtime reference mark failed");
        const auto start_begin=Clock::now();require(run.step(RuntimeStart{},1)==Error::None,"runtime start failed");const auto start_end=Clock::now();
        const auto order=runtime_order(run);
        const auto submit_begin=Clock::now();require(run.step(order,2)==Error::None,"runtime submit failed");const auto submit_end=Clock::now();
        require(run.trace().back().core_result && run.trace().back().core_result->order,"runtime submit has no order");
        const auto id=*run.trace().back().core_result->order;
        const auto accept_time=wait_pending(run);
        const auto accept_pump_begin=Clock::now();require(run.step(RuntimePump{8},3)==Error::None,"runtime accept pump failed");const auto accept_pump_end=Clock::now();
        require(run.core().state().orders.at(id).execution()==ExecutionState::Working,"runtime acceptance did not reach Working");
        const auto fill_begin=Clock::now();require(run.step(RuntimeFill{id,"runtime-attribution-fill",1,499},4)==Error::None,"runtime fill submit failed");const auto fill_end=Clock::now();
        const auto fill_time=wait_pending(run);
        const auto fill_pump_begin=Clock::now();require(run.step(RuntimePump{8},5)==Error::None,"runtime fill pump failed");const auto fill_pump_end=Clock::now();
        require(run.core().state().positions.booked()[0]==1,"runtime fill did not book one lot");
        const auto finish_begin=Clock::now();require(run.step(RuntimeFinish{},6)==Error::None,"runtime finish failed");const auto finish_end=Clock::now();
        require(run.peer_query().has_value(),"runtime finish returned no peer query");
        start_step.push_back(elapsed(start_begin,start_end));
        submit_step.push_back(elapsed(submit_begin,submit_end));
        accept_ready.push_back(elapsed(submit_begin,accept_time));
        accept_post.push_back(accept_time>submit_end?elapsed(submit_end,accept_time):0);
        accept_pump.push_back(elapsed(accept_pump_begin,accept_pump_end));
        accept_roundtrip.push_back(elapsed(submit_begin,accept_pump_end));
        fill_step.push_back(elapsed(fill_begin,fill_end));
        fill_ready.push_back(elapsed(fill_begin,fill_time));
        fill_post.push_back(fill_time>fill_end?elapsed(fill_end,fill_time):0);
        fill_pump.push_back(elapsed(fill_pump_begin,fill_pump_end));
        fill_roundtrip.push_back(elapsed(fill_begin,fill_pump_end));
        finish_step.push_back(elapsed(finish_begin,finish_end));
    }
    const std::string roles="owner caller thread; LocalAdapterSession worker thread";
    const std::string completion="one runtime per sample: ReferenceMark, Start, Submit, Pump(accept), Fill, Pump(fill), Finish; worker joined";
    auto add=[&](std::string scenario,std::string metric,std::string kind,std::string derivation,std::vector<std::uint64_t>&& samples){
        auto& p=add_profile(out,"runtime",std::move(scenario),std::move(metric),std::move(kind),roles,completion,std::move(derivation));
        p.operations=samples.size();p.producer_threads=1;p.consumer_threads=1;p.closed=true;p.samples=std::move(samples);
    };
    add("accept","start_step","direct","direct LocalRuntimeRunner::step(RuntimeStart) on owner thread",std::move(start_step));
    add("accept","submit_step","direct","direct LocalRuntimeRunner::step(SubmitOrder) on owner thread",std::move(submit_step));
    add("accept","ready","direct","owner-observed time from submit start until pending_outcomes first nonzero; includes polling interval",std::move(accept_ready));
    add("accept","post_submit_inferred","inferred_post_submit_wait","ready time minus submit return; includes worker scheduling, queue, report delivery and polling; not worker-only",std::move(accept_post));
    add("accept","pump_step","direct","direct LocalRuntimeRunner::step(RuntimePump) on owner thread after outcome is ready",std::move(accept_pump));
    add("accept","roundtrip","direct","owner-observed submit start to accept pump return; includes wait/poll and owner apply",std::move(accept_roundtrip));
    add("fill","submit_step","direct","direct LocalRuntimeRunner::step(RuntimeFill) on owner thread",std::move(fill_step));
    add("fill","ready","direct","owner-observed time from fill submit start until pending_outcomes first nonzero; includes polling interval",std::move(fill_ready));
    add("fill","post_submit_inferred","inferred_post_submit_wait","ready time minus fill submit return; includes worker scheduling, queue, report delivery and polling; not worker-only",std::move(fill_post));
    add("fill","pump_step","direct","direct LocalRuntimeRunner::step(RuntimePump) on owner thread after fill outcome is ready",std::move(fill_pump));
    add("fill","roundtrip","direct","owner-observed fill submit start to fill pump return; includes wait/poll and owner apply",std::move(fill_roundtrip));
    add("finish","step","direct","direct LocalRuntimeRunner::step(RuntimeFinish); includes worker close, drain and join",std::move(finish_step));
}
} // namespace

int main(int argc,char** argv){
    Options arguments;
    try{arguments=options(argc,argv);}catch(const std::exception& e){
        std::cerr<<"usage: executable [--samples 1..5000]: "<<e.what()<<'\n';return 2;
    }
    try{
        std::vector<Profile> profiles;
        queue_1p1c(arguments.samples,profiles);
        queue_2p1c(arguments.samples,profiles);
        queue_full(arguments.samples,profiles);
        queue_timeout(arguments.samples,profiles);
        queue_close(arguments.samples,profiles);
        queue_wait(arguments.samples,profiles);
        signal_profiles(arguments.samples,profiles);
        runtime_profiles(arguments.samples,profiles);
        std::size_t total=0;for(const auto& p:profiles)total+=p.samples.size();
        std::cout<<"{\"schema\":\"p03.queue-signal-runtime-probe.v1\",\"origin\":\"LocalFixture\",\"execution_origin\":\"LocalSimulator\",\"clock\":\"steady_clock\",\"unit\":\"nanoseconds\",\"clock_period_num\":"
            <<Clock::period::num<<",\"clock_period_den\":"<<Clock::period::den
            <<",\"samples_per_profile\":"<<arguments.samples<<",\"profile_count\":"<<profiles.size()<<",\"total_samples\":"<<total
            <<",\"nearest_rank_percentiles\":true,\"p999_supported\":false,\"values_additive\":false,\"local_sim_is_not_exchange\":true,\"setup_included\":false,\"external_checks_included\":false,\"timer_overhead_subtracted\":false,\"direct_measurements\":[\"queue enqueue/dequeue/residence\",\"queue full rejection\",\"queue timeout\",\"queue close/drain\",\"queue wait/wake\",\"WorkSignal notify/close/immediate\",\"runtime start/submit/pump/finish step\",\"runtime owner-observed ready/roundtrip\"],\"inferred_measurements\":[\"runtime post-submit wait (not worker-only)\"],\"not_directly_measured\":[\"worker execution duration\",\"queue residence inside LocalAdapterSession\",\"report-delivery timestamp\",\"polling interval\",\"exchange/CTP latency\"],\"runtime_boundary\":\"LocalSimulator through LocalRuntimeRunner; not a real exchange or CTP latency\",\"waitsignal_timeout\":{\"status\":\"not_applicable\",\"reason\":\"WorkSignal exposes no timed wait API; timeout cost is measured on BoundedQueue pop_until/push_until instead\"},\"profiles\":[";
        bool first=true;for(const auto& profile:profiles){if(!first)std::cout<<',';first=false;write_profile(std::cout,profile);}
        std::cout<<"]}\n";return std::cout.good()?0:1;
    }catch(const std::exception& e){std::cerr<<"FAIL: queue/signal/runtime probe: "<<e.what()<<'\n';return 1;}
}
