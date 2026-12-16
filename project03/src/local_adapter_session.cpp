#include "p03/local_adapter_session.hpp"
namespace p03 {
namespace {
LocalGateConfig gate_config(const CoreLoop& core,std::uint64_t heartbeat_ms){
    if(heartbeat_ms==0 || heartbeat_ms>60000)throw std::invalid_argument("explicit heartbeat budget 1..60000 ms required");
    return {core.config().instance,{"local.adapter.session"},core.scope(),core.config().strategy,
    {1},{{{"local.adapter.memory"},{1}},{1}},64,std::chrono::milliseconds{static_cast<std::int64_t>(heartbeat_ms)}};}
}
LocalAdapterSession::LocalAdapterSession(CoreLoop& core,LocalAdapterConfig c)
    :lease_(core),core_(core),owner_(std::this_thread::get_id()),config_(std::move(c)),session_id_{core.config().instance,config_.session_generation},gate_(gate_config(core,config_.heartbeat_ms)),commands_(config_.commands),cancels_(config_.cancels),fills_(config_.fills),reports_(config_.reports,gate_),ingress_(session_id_,1){
    const auto& p=config_.peer;const auto& rules=core.config().contract;
    if(core.config().trade_evidence_mode!=TradeEvidenceMode::Simulator || !core.state().orders.empty() || core.state().mode!=CoreMode::Ready ||
       config_.commands>64 || config_.reports>256 || config_.cancels>64 || config_.cancel_requests==0 || config_.cancel_requests>512 ||
       config_.fills>256 || config_.fill_requests==0 || config_.fill_requests>1024 ||
       config_.ttl_ms==0 || config_.ttl_ms>60000 || p.account!=core.scope().account || p.rules.instrument!=rules.instrument ||
       p.rules.exchange!=rules.exchange || p.rules.day!=rules.day || p.rules.low!=rules.low || p.rules.high!=rules.high ||
       p.rules.tick_step!=rules.tick_step || p.rules.min_lots!=rules.min_lots || p.rules.max_lots!=rules.max_lots || p.rules.lot_step!=rules.lot_step ||
       p.initial_positions!=core.config().anchor.booked || p.initial_budget!=core.config().risk.local_funds ||
       p.opening_margin_per_lot!=core.config().risk.opening_margin_per_lot || p.fee_per_lot!=core.config().risk.fee_per_lot || config_.session_generation==0)
        throw std::invalid_argument("matching explicit local adapter profile required");
}
LocalAdapterSession::CoreLease::CoreLease(CoreLoop& core):core_(core){
    if(core_.local_adapter_attached_.exchange(true))throw std::logic_error("core already has a local adapter session");
}
LocalAdapterSession::CoreLease::~CoreLease(){core_.local_adapter_attached_.store(false);}
void LocalAdapterSession::require_owner() const {if(std::this_thread::get_id()!=owner_)throw std::logic_error("core owner thread required");}
LocalAdapterSession::~LocalAdapterSession(){
    normal_shutdown_=true;gate_.close(LocalGateReason::Kill);commands_.close();cancels_.close();fills_.close();wake_.close();
    if(worker_.valid()){
        try{(void)worker_.get();}
        catch(...){worker_failure_=std::current_exception();}
    }
    // A destructor cannot propagate an exception. If the owner never called
    // finish(), fail closed instead of silently discarding a worker failure.
    if(worker_failure_ && !worker_failure_reported_)std::terminate();
}
LocalDispatchSubmission LocalAdapterSession::submit(const SubmitOrder& input,LogicalTime at){
    require_owner();last_owner_time_=at;LocalDispatchSubmission result;
    if(gate_.heartbeat()!=Error::None){result.dispatch=Error::Halted;return result;}
    if(closed_ || !gate_.snapshot().open){result.dispatch=Error::Halted;return result;}
    if(at>std::numeric_limits<LogicalTime>::max()-config_.ttl_ms){result.dispatch=Error::IdExhausted;return result;}
    result.core=core_.step(input,at);
    gate_.heartbeat(); // A long owner turn cannot silently renew an already expired lease.
    if(result.core.error!=Error::None || !result.core.applied || !result.core.order){result.dispatch=result.core.error;return result;}
    try{
        const auto& order=core_.state().orders.at(*result.core.order);
        Job job{{},SimOrderRequest{order.id(),order.intent(),core_.config().strategy,order.client_id()},at,std::chrono::steady_clock::now()};
        DispatchAuthorizationFact fact{{result.core.command.instance,result.core.command.serial},result.core.command,order.id(),order.reservation(),
            {"local.adapter.session"},core_.scope(),gate_.snapshot().epoch,{{{"local.adapter.memory"},{1}},{1}},at+config_.ttl_ms,core_.config().strategy};
        const auto authorization=gate_.enqueue(std::move(fact));result.dispatch=authorization.first;result.permit=authorization.second;
        if(!result.permit)return result;
        job.permit=*result.permit;
        if(commands_.try_push(std::move(job))!=QueueResult::Success){
            gate_.close(LocalGateReason::Capacity);gate_.abort_before_call(*result.permit);result.dispatch=Error::Capacity;
        }else wake_.notify();
    }catch(...){gate_.close(LocalGateReason::Capacity);throw;}
    return result;
}
void LocalAdapterSession::start(){require_owner();if(closed_ || worker_.valid())throw std::logic_error("local adapter start once before finish");
    gate_.heartbeat();
    try{worker_=std::async(std::launch::async,[this]{return work();});}catch(...){gate_.close(LocalGateReason::Capacity);throw;}
}
LocalCancelSubmission LocalAdapterSession::cancel(OrderId id,LogicalTime at){
    require_owner();last_owner_time_=at;LocalCancelSubmission result;
    gate_.heartbeat(); // Does not block the restricted cancel lane after expiry.
    if(closed_){result.dispatch=Error::Halted;return result;}
    if(cancel_requests_>=config_.cancel_requests || cancels_.snapshot().size==config_.cancels){result.dispatch=Error::Capacity;return result;}
    const auto it=core_.state().orders.find(id);
    if(it==core_.state().orders.end()){result.dispatch=Error::UnknownOrder;return result;}
    if(it->second.execution()==ExecutionState::Created){result.dispatch=Error::Blocked;return result;}
    result.core=core_.step(RequestCancel{id},at);result.dispatch=result.core.error;
    if(result.core.error!=Error::None || !result.core.applied || !result.core.cancel)return result;
    ++cancel_requests_;
    if(cancels_.try_push(CancelJob{id,*result.core.cancel})!=QueueResult::Success){gate_.close(LocalGateReason::Capacity);result.dispatch=Error::Capacity;}
    else wake_.notify();
    return result;
}
Error LocalAdapterSession::simulate_fill(OrderId id,std::string trade_id,Lots quantity,Ticks price){
    require_owner();gate_.heartbeat();if(closed_)return Error::Halted;
    if(trade_id.empty() || trade_id.size()>128 || quantity<=0 || quantity>max_input_lots || price<=0 || price>max_input_ticks)return Error::InvalidInput;
    const auto found=core_.state().orders.find(id);if(found==core_.state().orders.end())return Error::UnknownOrder;
    if(found->second.execution()==ExecutionState::Created)return Error::Blocked;
    if(fill_requests_>=config_.fill_requests)return Error::Capacity;
    const auto result=fills_.try_push(FillJob{id,std::move(trade_id),quantity,price});
    if(result!=QueueResult::Success)return Error::Capacity;
    ++fill_requests_;wake_.notify();return Error::None;
}
StepResult LocalAdapterSession::kill(LogicalTime at){require_owner();last_owner_time_=at;gate_.close(LocalGateReason::Kill);return core_.step(KillRequested{},at);}
LocalAdapterReceive LocalAdapterSession::receive(){
    return receive_checked(last_owner_time_);
}
LocalAdapterReceive LocalAdapterSession::receive_checked(LogicalTime at){
    require_owner();
    last_owner_time_=at;
    if(retained_)throw std::logic_error("retained evidence requires explicit retry before raw receive");
    sync_delivery_fault(at);
    if(ingress_.faulted())return {QueueResult::Empty,{},ingress_.snapshot().first_fault};
    auto received=reports_.try_receive();
    if(received.result!=QueueResult::Success){
        sync_delivery_fault(at);
        return {received.result,{},ingress_.snapshot().first_fault};
    }
    if(!received.value)return {received.result,{},ingress_.snapshot().first_fault};
    const auto observation=ingress_.observe(received.value->ingress,at);
    if(!observation.accepted){
        close_ingress_fault(observation.kind);
        return {QueueResult::Success,{},ingress_.snapshot().first_fault};
    }
    return {QueueResult::Success,std::move(received.value),{}};
}
std::size_t LocalAdapterSession::retained_reports() const {
    require_owner();return retained_?retained_->reply.reports.size()-report_index_:0;
}
LocalIngressSnapshot LocalAdapterSession::ingress_snapshot() const {
    require_owner();
    auto result=ingress_.snapshot();
    result.last_assigned_sequence=last_assigned_sequence_.load();
    result.first_undelivered_sequence=first_undelivered_sequence_.load();
    result.delivery_stopped=result.delivery_stopped||delivery_stopped_.load();
    result.exhausted=result.exhausted||delivery_exhausted_.load();
    return result;
}
void LocalAdapterSession::sync_delivery_fault(LogicalTime at){
    if(reports_.snapshot().size!=0)return; // Drain accepted outcomes before declaring the missing tail.
    if(delivery_exhausted_.load()){if(!exhaustion_recorded_.exchange(true))ingress_.record_exhausted(at);return;}
    if(!delivery_stopped_.load())return;
    if(delivery_fault_recorded_.exchange(true))return;
    const auto first=first_undelivered_sequence_.load();
    if(first!=0)ingress_.record_delivery_failure(first,last_assigned_sequence_.load(),at);
}
void LocalAdapterSession::close_ingress_fault(LocalIngressFaultKind kind){
    if(kind==LocalIngressFaultKind::CounterExhausted)gate_.close(LocalGateReason::CounterExhausted);
    else gate_.close(LocalGateReason::ReportLoss);
}
Error LocalAdapterSession::deliver_outcome(LocalAdapterOutcome outcome){
    if(delivery_stopped_.load())return Error::Halted;
    if(next_sequence_==0){delivery_exhausted_=true;delivery_stopped_=true;gate_.close(LocalGateReason::CounterExhausted);return Error::IdExhausted;}
    const auto sequence=next_sequence_;
    next_sequence_=sequence==std::numeric_limits<std::uint64_t>::max()?0:sequence+1;
    outcome.ingress={session_id_,sequence};
    last_assigned_sequence_.store(sequence);
    const auto result=reports_.try_deliver(std::move(outcome));
    if(result==QueueResult::Success)return Error::None;
    if(result==QueueResult::Full){
        std::uint64_t expected=0;first_undelivered_sequence_.compare_exchange_strong(expected,sequence);
        delivery_stopped_=true;return Error::Capacity;
    }
    delivery_stopped_=true;
    if(result==QueueResult::Closed && normal_shutdown_.load())return Error::Halted;
    gate_.close(LocalGateReason::ReportLoss);return Error::Halted;
}
Error LocalAdapterSession::apply_retained(LogicalTime at){
    try{
        while(report_index_<retained_->reply.reports.size()){
            const auto result=core_.step(retained_->reply.reports[report_index_],at);
            if(result.error!=Error::None && result.error!=Error::Duplicate){gate_.close(LocalGateReason::EvidenceFailure);return result.error;}
            ++report_index_;
        }
        const auto error=retained_->error;retained_.reset();report_index_=0;return error;
    }catch(...){gate_.close(LocalGateReason::EvidenceFailure);throw;}
}
Error LocalAdapterSession::process_reports(LogicalTime at){
    require_owner();gate_.heartbeat();last_owner_time_=at;if(retained_)return Error::Blocked;
    auto incoming=receive_checked(at);
    if(incoming.fault)return Error::Halted;
    if(incoming.queue!=QueueResult::Success)return Error::None;
    if(!incoming.value)return Error::Halted;
    retained_.emplace(std::move(*incoming.value));report_index_=0;return apply_retained(at);
}
Error LocalAdapterSession::retry_reports(LogicalTime at){require_owner();last_owner_time_=at;gate_.heartbeat();return retained_?apply_retained(at):Error::None;}
StepResult LocalAdapterSession::sync_faults(LogicalTime at){
    require_owner();gate_.heartbeat();last_owner_time_=at;sync_delivery_fault(at);const auto observed=gate_.snapshot();
    const RuntimeFaultState fault{observed.reasons&std::uint32_t{126},observed.latch.value,observed.loss.value};
    if(fault.reasons==0 || fault==core_.state().runtime_fault)return {};
    return core_.step(LocalRuntimeFault{core_.scope(),core_.config().instance,fault},at);
}
LocalPumpResult LocalAdapterSession::pump(LogicalTime at,std::size_t budget){
    require_owner();LocalPumpResult result;last_owner_time_=at;
    if(budget==0 || budget>64){result.error=Error::InvalidInput;return result;}
    auto sync=[&]{const auto fault=sync_faults(at);result.fault_updates+=fault.applied;return fault.error;};
    result.error=sync();
    if(result.error!=Error::None && result.error!=Error::Duplicate){result.retained_reports=retained_reports();return result;}
    result.error=Error::None;
    if(retained_){result.error=Error::Blocked;result.retained_reports=retained_reports();return result;}
    while(result.outcomes<budget && reports_.snapshot().size!=0){
        // Only this owner consumes the queue; a positive size cannot disappear under another consumer.
        const auto error=process_reports(at);++result.outcomes;
        if(error!=Error::None && error!=Error::Duplicate){result.error=error;break;}
    }
    sync_delivery_fault(at);
    if(ingress_.faulted()){
        result.ingress_fault=ingress_.snapshot().first_fault;
        if(result.error==Error::None)result.error=Error::Halted;
    }
    const auto fault_error=sync();
    if(result.error==Error::None && fault_error!=Error::None && fault_error!=Error::Duplicate)result.error=fault_error;
    result.retained_reports=retained_reports();
    result.budget_exhausted=result.outcomes==budget && reports_.snapshot().size!=0;
    return result;
}
const SimQueryResult& LocalAdapterSession::finish(){
    require_owner();
    if(final_)return *final_;
    if(worker_failure_){worker_failure_reported_=true;std::rethrow_exception(worker_failure_);}
    gate_.heartbeat();
    if(!worker_.valid()){
        if(closed_)throw std::logic_error("local adapter finish has no result or worker failure");
        start();
    }
    normal_shutdown_=true;closed_=true;commands_.close();cancels_.close();fills_.close();wake_.close();
    try{final_=worker_.get();}
    catch(...){
        worker_failure_=std::current_exception();worker_failure_reported_=true;
        gate_.close(LocalGateReason::ReportLoss);std::rethrow_exception(worker_failure_);
    }
    sync_delivery_fault(last_owner_time_);
    if(const auto snapshot=ingress_.snapshot();snapshot.first_fault)close_ingress_fault(snapshot.first_fault->kind);
    else gate_.close(LocalGateReason::Kill);
    return *final_;
}
SimQueryResult LocalAdapterSession::work(){
    try{
        LocalSimVenue venue(config_.peer); // Constructed, queried and destroyed exclusively on this worker.
        for(;;){
            std::size_t controls=0;bool stop=false;
            for(;controls<4;++controls){auto control=cancels_.try_pop();if(control.result!=QueueResult::Success)break;
                const auto job=*control.value;LocalAdapterOutcome outcome{{},job.order,Error::None,true,venue.cancel(job.order,job.action),job.action};
                outcome.error=outcome.reply.error;if(deliver_outcome(std::move(outcome))!=Error::None){stop=true;break;}
            }
            if(stop)break;
            auto fill=fills_.try_pop();const bool filled=fill.result==QueueResult::Success;
            if(filled){auto& job=*fill.value;LocalAdapterOutcome outcome{{},job.order,Error::None,true,venue.execute_fill(job.order,std::move(job.trade_id),job.quantity,job.price)};
                outcome.error=outcome.reply.error;if(deliver_outcome(std::move(outcome))!=Error::None)break;}
            auto message=commands_.try_pop();
            if(message.result==QueueResult::Closed){if(cancels_.snapshot().size==0 && fills_.snapshot().size==0)break;continue;}
            if(message.result!=QueueResult::Success){if(controls==0 && !filled)wake_.wait();continue;}
            auto& job=*message.value;
            auto now=[&]{const auto elapsed=std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now()-job.queued_at).count();
                const auto age=static_cast<std::uint64_t>(elapsed);return age>std::numeric_limits<LogicalTime>::max()-job.at?std::numeric_limits<LogicalTime>::max():job.at+age;};
            LocalAdapterOutcome outcome{job.permit,job.request.order,gate_.claim(job.permit,now()),false,{}};
            if(outcome.error==Error::None)outcome.error=gate_.try_commit_call(job.permit,now());
            if(outcome.error==Error::None){
                outcome.called=true;outcome.reply=venue.receive(job.request);outcome.error=outcome.reply.error;
                gate_.call_returned(job.permit); // Return does not attest that the order was never accepted.
            }else gate_.abort_before_call(job.permit);
            if(deliver_outcome(std::move(outcome))!=Error::None)break;
        }
        return venue.query({config_.peer.model_epoch,1});
    }catch(...){gate_.close(LocalGateReason::ReportLoss);throw;}
}
}
