#pragma once
#include "p03/local_sim.hpp"
#include "p03/local_critical_inbox.hpp"
#include "p03/work_signal.hpp"
#include <atomic>
#include <cstdint>
#include <exception>
#include <future>
#include <limits>
#include <optional>
#include <thread>
namespace p03 {
struct LocalAdapterConfig {SimConfig peer;std::size_t commands{16},reports{32};std::uint64_t ttl_ms{5000};std::size_t cancels{8},cancel_requests{64},fills{8},fill_requests{256};std::uint64_t heartbeat_ms{5000};std::uint64_t session_generation{1};};
struct LocalCancelSubmission {StepResult core;Error dispatch{Error::Blocked};};
struct LocalDispatchSubmission {StepResult core;Error dispatch{Error::Blocked};std::optional<DispatchPermitId> permit;};
struct AdapterSessionId {
    std::uint64_t instance{},generation{};
    bool operator==(const AdapterSessionId&) const = default;
};
struct AdapterIngressEnvelope {
    AdapterSessionId session;std::uint64_t sequence{};
    bool operator==(const AdapterIngressEnvelope&) const = default;
};
enum class LocalIngressFaultKind : std::uint8_t {
    None,Accepted,ImmediateDuplicate,StaleOrDuplicate,Gap,InvalidSequence,CounterExhausted,DeliveryFull,WrongSession
};
struct LocalIngressFault {
    LocalIngressFaultKind kind{LocalIngressFaultKind::None};
    AdapterSessionId source_session;
    std::uint64_t expected_sequence{},observed_sequence{};
    std::uint64_t first_missing_sequence{},last_missing_sequence{},missing_count{};
    std::uint64_t fault_count{1};
    LogicalTime first_observed_at{},last_observed_at{};
    bool range_known{},delivery_stopped{};
};
struct LocalIngressSnapshot {
    AdapterSessionId active_session;
    std::uint64_t expected_sequence{1},last_accepted_sequence{};
    std::uint64_t last_assigned_sequence{},first_undelivered_sequence{};
    std::uint64_t fault_count{};
    bool exhausted{},delivery_stopped{};
    std::optional<LocalIngressFault> first_fault;
};
struct LocalIngressObservation {LocalIngressFaultKind kind{LocalIngressFaultKind::None};bool accepted{};};
class LocalIngressTracker {
public:
    explicit LocalIngressTracker(AdapterSessionId active,std::uint64_t first_expected=1)
        :active_(active),expected_(first_expected),last_accepted_(first_expected==0?throw std::invalid_argument("ingress sequence must start at 1"):first_expected-1){}
    LocalIngressObservation observe(const AdapterIngressEnvelope& envelope,LogicalTime at=0){
        if(fault_){record_again(at);return {fault_->kind,false};}
        if(envelope.session!=active_)return record_fault(LocalIngressFaultKind::WrongSession,envelope,at);
        if(envelope.sequence==0)return record_fault(LocalIngressFaultKind::InvalidSequence,envelope,at);
        if(exhausted_)return record_fault(LocalIngressFaultKind::CounterExhausted,envelope,at);
        if(envelope.sequence==expected_){
            last_accepted_=envelope.sequence;
            if(expected_==std::numeric_limits<std::uint64_t>::max())exhausted_=true;else ++expected_;
            return {LocalIngressFaultKind::Accepted,true};
        }
        if(envelope.sequence==last_accepted_)return record_fault(LocalIngressFaultKind::ImmediateDuplicate,envelope,at);
        if(envelope.sequence<expected_)return record_fault(LocalIngressFaultKind::StaleOrDuplicate,envelope,at);
        const auto first=expected_,last=envelope.sequence-1,count=envelope.sequence-expected_;
        return record_fault(LocalIngressFaultKind::Gap,envelope,at,first,last,count,true);
    }
    void record_delivery_failure(std::uint64_t first_undelivered,std::uint64_t last_assigned,LogicalTime at){
        if(first_undelivered==0)return;
        if(fault_){record_again(at);return;}
        const auto last=last_assigned<first_undelivered?first_undelivered:last_assigned;
        const auto count=saturating_add(last-first_undelivered,1);
        fault_=LocalIngressFault{LocalIngressFaultKind::DeliveryFull,active_,expected_,first_undelivered,
            first_undelivered,last,count,1,at,at,true,true};
        last_observed_at_=at;
    }
    void record_exhausted(LogicalTime at){
        if(fault_){record_again(at);return;}
        exhausted_=true;
        fault_=LocalIngressFault{LocalIngressFaultKind::CounterExhausted,active_,expected_,0,
            expected_,expected_,0,1,at,at,false,true};
        last_observed_at_=at;
    }
    [[nodiscard]] bool faulted() const {return fault_.has_value();}
    [[nodiscard]] std::uint64_t expected() const {return expected_;}
    [[nodiscard]] std::uint64_t last_accepted() const {return last_accepted_;}
    [[nodiscard]] LocalIngressSnapshot snapshot() const {
        return {active_,expected_,last_accepted_,0,0,fault_?fault_->fault_count:0,exhausted_,fault_?fault_->delivery_stopped:false,fault_};
    }
private:
    static std::uint64_t saturating_add(std::uint64_t a,std::uint64_t b){
        return a>std::numeric_limits<std::uint64_t>::max()-b?std::numeric_limits<std::uint64_t>::max():a+b;
    }
    void record_again(LogicalTime at){
        fault_->fault_count=saturating_add(fault_->fault_count,1);fault_->last_observed_at=at;last_observed_at_=at;
    }
    LocalIngressObservation record_fault(LocalIngressFaultKind kind,const AdapterIngressEnvelope& envelope,LogicalTime at,
        std::uint64_t first_missing=0,std::uint64_t last_missing=0,std::uint64_t missing_count=0,bool range_known=false){
        if(fault_){record_again(at);return {fault_->kind,false};}
        fault_=LocalIngressFault{kind,envelope.session,expected_,envelope.sequence,first_missing,last_missing,
            missing_count,1,at,at,range_known,true};
        last_observed_at_=at;
        return {kind,false};
    }
    AdapterSessionId active_;std::uint64_t expected_,last_accepted_;bool exhausted_{};
    std::optional<LocalIngressFault> fault_;LogicalTime last_observed_at_{};
};
struct LocalAdapterOutcome {DispatchPermitId permit;OrderId order;Error error;bool called{};SimReply reply;std::optional<CancelActionId> cancel{};AdapterIngressEnvelope ingress{};};
struct LocalAdapterReceive {
    QueueResult queue{QueueResult::Empty};std::optional<LocalAdapterOutcome> value;std::optional<LocalIngressFault> fault;
};
struct LocalPumpResult {
    Error error{Error::None};std::size_t outcomes{},fault_updates{},retained_reports{};bool budget_exhausted{};
    std::optional<LocalIngressFault> ingress_fault;
};
// Two-context local experiment: caller owns CoreLoop, worker exclusively owns venue.
// Core acceptance -> copied command -> local-memory permit; not a durable SDK authorization.
class LocalAdapterSession {
    friend class LocalRuntimeRunner;
    friend struct LocalAdapterTestPeer; // Private test seam; no public methods or runtime behavior.
public:
    LocalAdapterSession(CoreLoop&,LocalAdapterConfig);
    // A worker failure is retained and rethrown by finish(); if the owner never
    // calls finish(), destruction joins and then terminates instead of swallowing it.
    ~LocalAdapterSession();
    LocalAdapterSession(const LocalAdapterSession&)=delete;
    LocalAdapterSession& operator=(const LocalAdapterSession&)=delete;
    LocalDispatchSubmission submit(const SubmitOrder&,LogicalTime);
    LocalCancelSubmission cancel(OrderId,LogicalTime); // Confirmed working orders only; available while new-order gate is closed.
    Error simulate_fill(OrderId,std::string trade_id,Lots,Ticks); // Explicit local peer stimulus, never a new-order authorization.
    void start();
    StepResult kill(LogicalTime);
    LocalAdapterReceive receive(); // Checked ingress result; callers apply only accepted evidence.
    Error process_reports(LogicalTime); // Takes one outcome; failed evidence is retained until explicit retry.
    Error retry_reports(LogicalTime);
    StepResult sync_faults(LogicalTime); // Owner records current sticky gate faults as one ordered core input.
    LocalPumpResult pump(LogicalTime,std::size_t outcome_budget=8); // Nonblocking bounded owner turn; never retries retained failures implicitly.
    [[nodiscard]] std::size_t retained_reports() const;
    const SimQueryResult& finish(); // Closes command input, drains, joins, and returns detached peer query.
    [[nodiscard]] LocalGateSnapshot gate_snapshot() const {return gate_.snapshot();}
    [[nodiscard]] LocalIngressSnapshot ingress_snapshot() const;
    [[nodiscard]] WorkSignalSnapshot wake_snapshot() const {return wake_.snapshot();}
    [[nodiscard]] std::size_t pending_outcomes() const {require_owner();return reports_.snapshot().size;}
private:
    class CoreLease {
    public:
        explicit CoreLease(CoreLoop&);
        ~CoreLease();
        CoreLease(const CoreLease&)=delete;
        CoreLease& operator=(const CoreLease&)=delete;
    private:CoreLoop& core_;
    } lease_; // Acquired before reading core config, released only after worker shutdown.
    struct Job {DispatchPermitId permit;SimOrderRequest request;LogicalTime at;std::chrono::steady_clock::time_point queued_at;};
    struct CancelJob {OrderId order;CancelActionId action;};
    struct FillJob {OrderId order;std::string trade_id;Lots quantity;Ticks price;};
    CoreLoop& core_;const std::thread::id owner_;const LocalAdapterConfig config_;
    const AdapterSessionId session_id_;
    LocalDispatchGate gate_;BoundedQueue<Job> commands_;BoundedQueue<CancelJob> cancels_;BoundedQueue<FillJob> fills_;LocalCriticalInbox<LocalAdapterOutcome> reports_;
    WorkSignal wake_;
    LocalIngressTracker ingress_;
    std::atomic<std::uint64_t> last_assigned_sequence_{0},first_undelivered_sequence_{0};
    std::atomic<bool> delivery_stopped_{false},delivery_exhausted_{false},normal_shutdown_{false},delivery_fault_recorded_{false},exhaustion_recorded_{false};
    LogicalTime last_owner_time_{};
    std::future<SimQueryResult> worker_;std::optional<SimQueryResult> final_;
    std::exception_ptr worker_failure_{};bool worker_failure_reported_{};bool closed_{};
    std::optional<LocalAdapterOutcome> retained_;std::size_t report_index_{};
    std::size_t cancel_requests_{};
    std::size_t fill_requests_{};
    std::uint64_t next_sequence_{1};
    void require_owner() const;
    Error apply_retained(LogicalTime);
    LocalAdapterReceive receive_checked(LogicalTime);
    void sync_delivery_fault(LogicalTime);
    void close_ingress_fault(LocalIngressFaultKind);
    Error deliver_outcome(LocalAdapterOutcome);
    SimQueryResult work();
};
}
