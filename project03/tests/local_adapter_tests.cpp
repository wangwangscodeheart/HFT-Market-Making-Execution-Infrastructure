#include "fixture.hpp"
#include "p03/local_adapter_session.hpp"
#include "p03/local_query_review.hpp"
#include "../examples/quote_runner_scenario.hpp"
using namespace fixture;
namespace p03 { struct LocalAdapterTestPeer { static void deliver(LocalAdapterSession& session,LocalAdapterOutcome outcome){session.reports_.try_deliver(std::move(outcome));} static void set_next_sequence(LocalAdapterSession& session,std::uint64_t sequence){session.next_sequence_=sequence;session.ingress_=LocalIngressTracker(session.session_id_,sequence);} static void close_reports(LocalAdapterSession& session){session.reports_.close();} static Error deliver_outcome(LocalAdapterSession& session,LocalAdapterOutcome outcome){return session.deliver_outcome(std::move(outcome));} }; }
namespace {
bool await_working(LocalAdapterSession& session,CoreLoop& core,std::size_t count,LogicalTime at){
    const auto until=std::chrono::steady_clock::now()+std::chrono::seconds(3);
    while(std::chrono::steady_clock::now()<until){
        if(session.process_reports(at)!=Error::None)return false;
        std::size_t working=0;for(const auto& [id,order]:core.state().orders){(void)id;working+=order.execution()==ExecutionState::Working;}
        if(working==count)return true;std::this_thread::yield();
    }return false;
}
SubmitOrder request(const CoreLoop& core,Side side=Side::Buy,Ticks price=499){return {{core.scope().account,core.scope().contract.instrument,core.scope().day,side,Offset::Open,price,1},
    {core.scope().day,9*3600+60,core.scope().day},{},core.config().strategy};}
void apply_outcome(CoreLoop& core,const LocalAdapterOutcome& outcome,LogicalTime at){
    for(const auto& event:outcome.reply.reports)CHECK_EQ(core.step(event,at).error,Error::None);
}
}
TEST_CASE(ADAPTER_core_accepted_identity_crosses_thread_and_independent_peer_query_aligns){
    const auto c=example::quote_runner_config();CoreLoop core(c.core);CHECK_EQ(core.step(ReferenceMark{500},0).error,Error::None);
    LocalAdapterSession session(core,{c.peer});const auto sent=session.submit(request(core),1);
    CHECK(sent.core.applied);CHECK(sent.core.order);CHECK_EQ(sent.dispatch,Error::None);CHECK(sent.permit);
    const auto reservation=core.state().orders.at(*sent.core.order).reservation();CHECK(reservation.valid());
    session.start();const auto& query=session.finish();CHECK(query.snapshot);CHECK_EQ(query.snapshot->orders.size(),1U);
    auto outcome=session.receive();CHECK_EQ(outcome.queue,QueueResult::Success);CHECK(outcome.value->called);CHECK_EQ(outcome.value->order,*sent.core.order);CHECK_EQ(outcome.value->permit,*sent.permit);
    apply_outcome(core,*outcome.value,2);CHECK_EQ(session.receive().queue,QueueResult::Empty);
    CHECK_EQ(compare_local_query_with_core(query,query.snapshot->query,c.peer,core).status,LocalQueryStatus::Complete);
    CHECK(session.gate_snapshot().quiesced);CHECK(core.invariant());
}
TEST_CASE(ADAPTER_kill_before_worker_claim_does_not_call_or_release_core_reservation){
    const auto c=example::quote_runner_config();CoreLoop core(c.core);core.step(ReferenceMark{500},0);LocalAdapterSession session(core,{c.peer});
    const auto sent=session.submit(request(core),1);CHECK_EQ(sent.dispatch,Error::None);CHECK_EQ(session.kill(2).error,Error::None);
    const auto& query=session.finish();CHECK(query.snapshot);CHECK(query.snapshot->orders.empty());
    auto outcome=session.receive();CHECK(outcome.value);CHECK(!outcome.value->called);CHECK_EQ(outcome.value->error,Error::Halted);CHECK(outcome.value->reply.reports.empty());
    CHECK_EQ(core.state().orders.at(*sent.core.order).parts().possible,1);CHECK_EQ(core.state().mode,CoreMode::Killed);CHECK(session.gate_snapshot().quiesced);
}
TEST_CASE(ADAPTER_outbound_capacity_failure_keeps_both_core_reservations_and_closes_gate){
    const auto c=example::quote_runner_config();CoreLoop core(c.core);core.step(ReferenceMark{500},0);LocalAdapterSession session(core,{c.peer,1,4});
    const auto first=session.submit(request(core),1),second=session.submit(request(core,Side::Sell,501),2);
    CHECK_EQ(first.dispatch,Error::None);CHECK(second.core.applied);CHECK_EQ(second.dispatch,Error::Capacity);CHECK(!session.gate_snapshot().open);
    const auto& query=session.finish();CHECK(query.snapshot->orders.empty());CHECK_EQ(core.state().orders.size(),2U);
    for(const auto& [id,order]:core.state().orders){(void)id;CHECK_EQ(order.parts().possible,1);}
    CHECK(session.gate_snapshot().quiesced);
}
TEST_CASE(ADAPTER_report_overflow_stops_next_claim_and_drain_cannot_reopen){
    const auto c=example::quote_runner_config();CoreLoop core(c.core);core.step(ReferenceMark{500},0);LocalAdapterSession session(core,{c.peer,4,1});
    for(int i=0;i<3;++i)CHECK_EQ(session.submit(request(core,Side::Buy,499-i),static_cast<LogicalTime>(i+1)).dispatch,Error::None);
    const auto& query=session.finish();CHECK_EQ(query.snapshot->orders.size(),2U);CHECK(session.gate_snapshot().loss.value>=1);CHECK(!session.gate_snapshot().open);
    auto outcome=session.receive();CHECK(outcome.value);CHECK(outcome.value->called);apply_outcome(core,*outcome.value,4);
    CHECK_EQ(session.receive().queue,QueueResult::Empty);CHECK(!session.gate_snapshot().open);CHECK_EQ(core.state().orders.size(),3U);
    CHECK(compare_local_query_with_core(query,query.snapshot->query,c.peer,core).status!=LocalQueryStatus::Complete);
    for(const auto& [id,order]:core.state().orders){(void)id;CHECK_EQ(order.parts().held(),1);}CHECK(core.invariant());
}
TEST_CASE(ADAPTER_duplicate_client_and_core_rejection_never_create_extra_peer_orders){
    const auto c=example::quote_runner_config();CoreLoop core(c.core);core.step(ReferenceMark{500},0);LocalAdapterSession session(core,{c.peer});
    auto input=request(core);input.client_id=ClientOrderId{"adapter.test","one"};CHECK_EQ(session.submit(input,1).dispatch,Error::None);
    const auto duplicate=session.submit(input,2);CHECK_EQ(duplicate.core.error,Error::Duplicate);CHECK(!duplicate.permit);
    input.client_id.reset();input.intent.quantity=11;const auto invalid=session.submit(input,3);CHECK(!invalid.core.applied);CHECK(!invalid.permit);
    CHECK_EQ(session.finish().snapshot->orders.size(),1U);
}
TEST_CASE(ADAPTER_foreign_thread_cannot_write_core_and_profile_mismatch_is_rejected){
    const auto c=example::quote_runner_config();CoreLoop core(c.core);core.step(ReferenceMark{500},0);
    auto wrong=c.peer;wrong.account="foreign";CHECK_THROWS((LocalAdapterSession(core,{wrong})),std::invalid_argument);
    LocalAdapterSession session(core,{c.peer});const auto input=request(core);
    auto foreign=std::async(std::launch::async,[&]{try{session.submit(input,1);}catch(const std::logic_error&){return true;}return false;});
    CHECK(foreign.get());CHECK(core.state().orders.empty());CHECK(session.finish().snapshot->orders.empty());
}
TEST_CASE(ADAPTER_one_core_has_one_session_until_destruction_even_after_finish){
    const auto c=example::quote_runner_config();CoreLoop core(c.core);
    {
        LocalAdapterSession session(core,{c.peer});
        CHECK_THROWS((LocalAdapterSession(core,{c.peer})),std::logic_error);
        CHECK(session.finish().snapshot->orders.empty());
        CHECK_THROWS((LocalAdapterSession(core,{c.peer})),std::logic_error);
    }
    LocalAdapterSession replacement(core,{c.peer});CHECK(replacement.finish().snapshot->orders.empty());
}
TEST_CASE(ADAPTER_failed_constructor_releases_lease_before_valid_session_can_attach){
    const auto c=example::quote_runner_config();CoreLoop core(c.core);auto invalid=c.peer;invalid.fee_per_lot+=1;
    CHECK_THROWS((LocalAdapterSession(core,{invalid})),std::invalid_argument);
    LocalAdapterSession session(core,{c.peer});CHECK(session.finish().snapshot->orders.empty());
}
TEST_CASE(ADAPTER_foreign_thread_second_session_is_rejected_before_reading_core_state){
    const auto c=example::quote_runner_config();CoreLoop core(c.core);LocalAdapterSession session(core,{c.peer});
    auto second=std::async(std::launch::async,[&]{try{LocalAdapterSession duplicate(core,{c.peer});}catch(const std::logic_error&){return true;}return false;});
    CHECK(second.get());CHECK(session.finish().snapshot->orders.empty());
}
TEST_CASE(ADAPTER_failed_report_is_retained_until_explicit_retry_and_blocks_new_submission){
    const auto c=example::quote_runner_config();CoreLoop core(c.core);core.step(ReferenceMark{500},0);LocalAdapterSession session(core,{c.peer});
    const auto sent=session.submit(request(core),1);CHECK_EQ(sent.dispatch,Error::None);session.start();core.fail_next_commit_for_test();
    const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(3);Error failure=Error::None;
    while(std::chrono::steady_clock::now()<deadline){failure=session.process_reports(2);if(failure!=Error::None)break;std::this_thread::yield();}
    CHECK_EQ(failure,Error::InjectedFailure);CHECK_EQ(session.retained_reports(),1U);
    CHECK((session.gate_snapshot().reasons&static_cast<std::uint32_t>(LocalGateReason::EvidenceFailure))!=0);
    const auto state=core.canonical_state();CHECK_EQ(session.process_reports(3),Error::Blocked);CHECK_EQ(core.canonical_state(),state);
    CHECK_THROWS(session.receive(),std::logic_error);CHECK_EQ(session.submit(request(core,Side::Sell,501),3).dispatch,Error::Halted);
    CHECK_EQ(core.state().orders.size(),1U);CHECK_EQ(core.state().orders.at(*sent.core.order).execution(),ExecutionState::Created);
    const auto& query=session.finish();CHECK_EQ(session.retry_reports(4),Error::None);CHECK_EQ(session.retained_reports(),0U);
    CHECK_EQ(compare_local_query_with_core(query,query.snapshot->query,c.peer,core).status,LocalQueryStatus::Complete);
    const auto after=core.canonical_state();CHECK_EQ(session.retry_reports(5),Error::None);CHECK_EQ(core.canonical_state(),after);CHECK(!session.gate_snapshot().open);
}
TEST_CASE(ADAPTER_failed_first_outcome_cannot_be_skipped_to_apply_second){
    const auto c=example::quote_runner_config();CoreLoop core(c.core);core.step(ReferenceMark{500},0);LocalAdapterSession session(core,{c.peer});
    const auto first=session.submit(request(core),1),second=session.submit(request(core,Side::Buy,498),2);CHECK_EQ(first.dispatch,Error::None);CHECK_EQ(second.dispatch,Error::None);
    const auto& query=session.finish();core.fail_next_commit_for_test();CHECK_EQ(session.process_reports(3),Error::InjectedFailure);
    CHECK_EQ(session.process_reports(4),Error::Blocked);CHECK_EQ(core.state().orders.at(*second.core.order).execution(),ExecutionState::Created);
    CHECK_EQ(session.retry_reports(5),Error::None);CHECK_EQ(core.state().orders.at(*first.core.order).execution(),ExecutionState::Working);
    CHECK_EQ(session.process_reports(6),Error::None);CHECK_EQ(core.state().orders.at(*second.core.order).execution(),ExecutionState::Working);
    CHECK_EQ(compare_local_query_with_core(query,query.snapshot->query,c.peer,core).status,LocalQueryStatus::Complete);
    CHECK(core.invariant());CHECK_EQ(session.retained_reports(),0U);
}
TEST_CASE(ADAPTER_kill_blocks_new_orders_but_reserved_cancel_lane_reaches_peer_and_releases_only_on_terminal){
    const auto c=example::quote_runner_config();CoreLoop core(c.core);core.step(ReferenceMark{500},0);LocalAdapterSession session(core,{c.peer});
    const auto sent=session.submit(request(core),1);CHECK_EQ(sent.dispatch,Error::None);session.start();CHECK(await_working(session,core,1,2));
    CHECK_EQ(session.kill(3).error,Error::None);CHECK_EQ(session.submit(request(core,Side::Sell,501),4).dispatch,Error::Halted);
    const auto canceled=session.cancel(*sent.core.order,4);CHECK_EQ(canceled.dispatch,Error::None);CHECK(canceled.core.cancel);
    CHECK_EQ(core.state().orders.at(*sent.core.order).parts().possible,1);
    const auto& query=session.finish();CHECK_EQ(query.snapshot->orders[0].status,SimOrderStatus::Canceled);
    CHECK_EQ(session.process_reports(5),Error::None);CHECK_EQ(core.state().orders.at(*sent.core.order).parts().held(),0);
    CHECK_EQ(core.state().mode,CoreMode::Killed);CHECK(!session.gate_snapshot().open);
    CHECK_EQ(compare_local_query_with_core(query,query.snapshot->query,c.peer,core).status,LocalQueryStatus::Complete);
}
TEST_CASE(ADAPTER_cancel_report_failure_retains_ack_and_terminal_until_explicit_retry){
    const auto c=example::quote_runner_config();CoreLoop core(c.core);core.step(ReferenceMark{500},0);LocalAdapterSession session(core,{c.peer});
    const auto sent=session.submit(request(core),1);session.start();CHECK(await_working(session,core,1,2));session.kill(3);
    CHECK_EQ(session.cancel(*sent.core.order,4).dispatch,Error::None);const auto& query=session.finish();core.fail_next_commit_for_test();
    CHECK_EQ(session.process_reports(5),Error::InjectedFailure);CHECK_EQ(session.retained_reports(),2U);
    CHECK_EQ(core.state().orders.at(*sent.core.order).parts().possible,1);CHECK_EQ(session.process_reports(6),Error::Blocked);
    CHECK_EQ(session.retry_reports(7),Error::None);CHECK_EQ(session.retained_reports(),0U);CHECK_EQ(core.state().orders.at(*sent.core.order).parts().held(),0);
    CHECK_EQ(core.state().orders.at(*sent.core.order).cancel(),CancelState::Succeeded);
    CHECK_EQ(compare_local_query_with_core(query,query.snapshot->query,c.peer,core).status,LocalQueryStatus::Complete);CHECK(!session.gate_snapshot().open);
}
TEST_CASE(ADAPTER_cancel_budget_rejection_does_not_mark_second_order_cancel_requested){
    const auto c=example::quote_runner_config();CoreLoop core(c.core);core.step(ReferenceMark{500},0);LocalAdapterConfig config{c.peer};config.cancel_requests=1;
    LocalAdapterSession session(core,config);const auto first=session.submit(request(core),1),second=session.submit(request(core,Side::Buy,498),2);
    session.start();CHECK(await_working(session,core,2,3));session.kill(4);CHECK_EQ(session.cancel(*first.core.order,5).dispatch,Error::None);
    CHECK_EQ(session.cancel(*second.core.order,6).dispatch,Error::Capacity);CHECK_EQ(core.state().orders.at(*second.core.order).cancel(),CancelState::None);
    const auto& query=session.finish();CHECK_EQ(session.process_reports(7),Error::None);
    CHECK_EQ(core.state().orders.at(*first.core.order).parts().held(),0);CHECK_EQ(core.state().orders.at(*second.core.order).parts().possible,1);
    CHECK_EQ(compare_local_query_with_core(query,query.snapshot->query,c.peer,core).status,LocalQueryStatus::Complete);
}
TEST_CASE(ADAPTER_cancel_cannot_overtake_unconfirmed_new_order_or_run_after_finish){
    const auto c=example::quote_runner_config();CoreLoop core(c.core);core.step(ReferenceMark{500},0);LocalAdapterSession session(core,{c.peer});
    const auto sent=session.submit(request(core),1);const auto before=core.canonical_state();CHECK_EQ(session.cancel(*sent.core.order,2).dispatch,Error::Blocked);
    CHECK_EQ(core.canonical_state(),before);CHECK_EQ(session.cancel({7,999},2).dispatch,Error::UnknownOrder);
    session.finish();CHECK_EQ(session.cancel(*sent.core.order,3).dispatch,Error::Halted);
}
TEST_CASE(ADAPTER_unified_signal_wakes_idle_worker_for_new_order_and_cancel){
    const auto c=example::quote_runner_config();CoreLoop core(c.core);core.step(ReferenceMark{500},0);LocalAdapterSession session(core,{c.peer});session.start();
    auto idle=[&]{const auto until=std::chrono::steady_clock::now()+std::chrono::seconds(3);while(std::chrono::steady_clock::now()<until){if(session.wake_snapshot().waiting)return true;std::this_thread::yield();}return false;};
    CHECK(idle());const auto sent=session.submit(request(core),1);CHECK_EQ(sent.dispatch,Error::None);CHECK(await_working(session,core,1,2));
    CHECK(idle());session.kill(3);CHECK_EQ(session.cancel(*sent.core.order,4).dispatch,Error::None);
    const auto& query=session.finish();CHECK_EQ(query.snapshot->orders[0].status,SimOrderStatus::Canceled);CHECK_EQ(session.process_reports(5),Error::None);
    CHECK_EQ(compare_local_query_with_core(query,query.snapshot->query,c.peer,core).status,LocalQueryStatus::Complete);
}
TEST_CASE(ADAPTER_finish_wakes_idle_worker_and_joins_without_timer_polling){
    const auto c=example::quote_runner_config();CoreLoop core(c.core);CHECK_EQ(core.step(ReferenceMark{500},0).error,Error::None);LocalAdapterSession session(core,{c.peer});session.start();
    const auto until=std::chrono::steady_clock::now()+std::chrono::seconds(3);bool idle=false;
    while(std::chrono::steady_clock::now()<until){if(session.wake_snapshot().waiting){idle=true;break;}std::this_thread::yield();}
    const auto& query=session.finish();CHECK(idle);CHECK(query.snapshot->orders.empty());CHECK(session.wake_snapshot().closed);CHECK(!session.wake_snapshot().waiting);
}
TEST_CASE(ADAPTER_report_loss_is_recorded_as_ordered_core_fault_without_releasing_risk){
    const auto c=example::quote_runner_config();CoreLoop core(c.core);core.step(ReferenceMark{500},0);LocalAdapterSession session(core,{c.peer,4,1});
    for(int i=0;i<3;++i)CHECK_EQ(session.submit(request(core,Side::Buy,499-i),static_cast<LogicalTime>(i+1)).dispatch,Error::None);
    session.finish();const auto synced=session.sync_faults(4);CHECK_EQ(synced.error,Error::None);CHECK(synced.applied);
    CHECK_EQ(core.state().runtime_fault.loss_generation,session.gate_snapshot().loss.value);CHECK(core.state().unknown_exposure);CHECK_EQ(core.state().mode,CoreMode::ConflictHalted);
    CHECK_EQ(session.process_reports(5),Error::None);const auto state=core.canonical_state();CHECK(!session.sync_faults(6).applied);CHECK_EQ(core.canonical_state(),state);
    for(const auto& [id,order]:core.state().orders){(void)id;CHECK_EQ(order.parts().held(),1);}CHECK(core.invariant());
}
TEST_CASE(ADAPTER_fault_record_failure_can_be_retried_and_evidence_retry_does_not_reactivate_core){
    const auto c=example::quote_runner_config();CoreLoop core(c.core);core.step(ReferenceMark{500},0);LocalAdapterSession session(core,{c.peer});
    CHECK_EQ(session.submit(request(core),1).dispatch,Error::None);const auto& query=session.finish();core.fail_next_commit_for_test();
    CHECK_EQ(session.process_reports(2),Error::InjectedFailure);CHECK_EQ(session.retained_reports(),1U);
    core.fail_next_commit_for_test();CHECK_EQ(session.sync_faults(3).error,Error::InjectedFailure);CHECK_EQ(core.state().runtime_fault,RuntimeFaultState{});
    CHECK_EQ(session.sync_faults(4).error,Error::None);CHECK_EQ(core.state().mode,CoreMode::ConflictHalted);
    CHECK_EQ(session.retry_reports(5),Error::None);CHECK_EQ(compare_local_query_with_core(query,query.snapshot->query,c.peer,core).status,LocalQueryStatus::Complete);
    CHECK_EQ(core.state().mode,CoreMode::ConflictHalted);CHECK(!session.gate_snapshot().open);
    const auto state=core.canonical_state();CHECK(!session.sync_faults(6).applied);CHECK_EQ(core.canonical_state(),state);
}
TEST_CASE(ADAPTER_economic_fill_after_kill_books_position_without_reopening_new_orders){
    const auto c=example::quote_runner_config();CoreLoop core(c.core);core.step(ReferenceMark{500},0);LocalAdapterSession session(core,{c.peer});
    auto input=request(core);input.intent.quantity=3;const auto sent=session.submit(input,1);session.start();CHECK(await_working(session,core,1,2));
    const auto required=core.state().funds.view().local_required;session.kill(3);
    CHECK_EQ(session.simulate_fill(*sent.core.order,"after-kill",1,499),Error::None);const auto& query=session.finish();CHECK_EQ(query.snapshot->positions[0],1);
    CHECK_EQ(core.state().positions.booked()[0],0);CHECK_EQ(session.process_reports(4),Error::None);CHECK_EQ(core.state().positions.booked()[0],1);
    CHECK_EQ(core.state().orders.at(*sent.core.order).parts().booked,1);CHECK_EQ(core.state().orders.at(*sent.core.order).parts().possible,2);
    CHECK_EQ(core.state().funds.view().local_required,required);CHECK_EQ(core.state().mode,CoreMode::Killed);CHECK(!session.gate_snapshot().open);
    CHECK_EQ(compare_local_query_with_core(query,query.snapshot->query,c.peer,core).status,LocalQueryStatus::Complete);
}
TEST_CASE(ADAPTER_failed_trade_commit_retains_economic_fact_and_retry_books_exactly_once){
    const auto c=example::quote_runner_config();CoreLoop core(c.core);core.step(ReferenceMark{500},0);LocalAdapterSession session(core,{c.peer});
    auto input=request(core);input.intent.quantity=2;const auto sent=session.submit(input,1);session.start();CHECK(await_working(session,core,1,2));
    CHECK_EQ(session.simulate_fill(*sent.core.order,"retry-fill",1,499),Error::None);const auto& query=session.finish();core.fail_next_commit_for_test();
    CHECK_EQ(session.process_reports(3),Error::InjectedFailure);CHECK_EQ(core.state().positions.booked()[0],0);CHECK(core.state().executions.records().empty());
    CHECK_EQ(session.retained_reports(),1U);CHECK_EQ(session.sync_faults(4).error,Error::None);CHECK_EQ(session.process_reports(5),Error::Blocked);
    CHECK_EQ(session.retry_reports(6),Error::None);CHECK_EQ(core.state().positions.booked()[0],1);CHECK_EQ(core.state().executions.records().size(),1U);
    const auto after=core.canonical_state();CHECK_EQ(session.retry_reports(7),Error::None);CHECK_EQ(core.canonical_state(),after);
    CHECK_EQ(core.state().mode,CoreMode::ConflictHalted);CHECK_EQ(compare_local_query_with_core(query,query.snapshot->query,c.peer,core).status,LocalQueryStatus::Complete);
}
TEST_CASE(ADAPTER_repeated_peer_trade_report_deduplicates_position_and_funds){
    const auto c=example::quote_runner_config();CoreLoop core(c.core);core.step(ReferenceMark{500},0);LocalAdapterSession session(core,{c.peer});
    auto input=request(core);input.intent.quantity=2;const auto sent=session.submit(input,1);session.start();CHECK(await_working(session,core,1,2));
    CHECK_EQ(session.simulate_fill(*sent.core.order,"same-fill",1,499),Error::None);CHECK_EQ(session.simulate_fill(*sent.core.order,"same-fill",1,499),Error::None);
    const auto& query=session.finish();CHECK_EQ(query.snapshot->trades.size(),1U);CHECK_EQ(session.process_reports(3),Error::None);
    const auto required=core.state().funds.view().local_required;CHECK_EQ(session.process_reports(4),Error::Duplicate);
    CHECK_EQ(core.state().positions.booked()[0],1);CHECK_EQ(core.state().executions.records().size(),1U);CHECK_EQ(core.state().funds.view().local_required,required);
    CHECK_EQ(compare_local_query_with_core(query,query.snapshot->query,c.peer,core).status,LocalQueryStatus::Complete);CHECK(core.invariant());
}
TEST_CASE(ADAPTER_fill_stimulus_validation_and_created_order_guard_do_not_change_core){
    const auto c=example::quote_runner_config();CoreLoop core(c.core);core.step(ReferenceMark{500},0);LocalAdapterSession session(core,{c.peer});
    const auto sent=session.submit(request(core),1);const auto before=core.canonical_state();
    CHECK_EQ(session.simulate_fill(*sent.core.order,"early",1,499),Error::Blocked);CHECK_EQ(session.simulate_fill({7,999},"unknown",1,499),Error::UnknownOrder);
    CHECK_EQ(session.simulate_fill(*sent.core.order,"",1,499),Error::InvalidInput);CHECK_EQ(session.simulate_fill(*sent.core.order,"bad",0,499),Error::InvalidInput);
    CHECK_EQ(core.canonical_state(),before);session.finish();CHECK_EQ(session.simulate_fill(*sent.core.order,"closed",1,499),Error::Halted);
}
TEST_CASE(ADAPTER_fill_budget_rejection_does_not_create_a_second_economic_trade){
    const auto c=example::quote_runner_config();CoreLoop core(c.core);core.step(ReferenceMark{500},0);LocalAdapterConfig config{c.peer};config.fill_requests=1;
    LocalAdapterSession session(core,config);auto input=request(core);input.intent.quantity=2;const auto sent=session.submit(input,1);session.start();CHECK(await_working(session,core,1,2));
    CHECK_EQ(session.simulate_fill(*sent.core.order,"one-fill",1,499),Error::None);CHECK_EQ(session.simulate_fill(*sent.core.order,"two-fill",1,499),Error::Capacity);
    const auto& query=session.finish();CHECK_EQ(query.snapshot->trades.size(),1U);CHECK_EQ(session.process_reports(3),Error::None);CHECK_EQ(core.state().positions.booked()[0],1);
    CHECK_EQ(compare_local_query_with_core(query,query.snapshot->query,c.peer,core).status,LocalQueryStatus::Complete);
}
TEST_CASE(PUMP_report_budget_yields_between_outcomes_and_empty_turn_does_not_call_core){
    const auto c=example::quote_runner_config();CoreLoop core(c.core);core.step(ReferenceMark{500},0);LocalAdapterSession session(core,{c.peer});
    const auto first=session.submit(request(core),1),second=session.submit(request(core,Side::Buy,498),2);const auto& query=session.finish();
    const auto a=session.pump(3,1);CHECK_EQ(a.error,Error::None);CHECK_EQ(a.outcomes,1U);CHECK(a.budget_exhausted);
    CHECK_EQ(core.state().orders.at(*first.core.order).execution(),ExecutionState::Working);CHECK_EQ(core.state().orders.at(*second.core.order).execution(),ExecutionState::Created);
    const auto b=session.pump(4,1);CHECK_EQ(b.outcomes,1U);CHECK(!b.budget_exhausted);CHECK_EQ(b.error,Error::None);
    CHECK_EQ(compare_local_query_with_core(query,query.snapshot->query,c.peer,core).status,LocalQueryStatus::Complete);
    const auto state=core.canonical_state();const auto empty=session.pump(5,8);CHECK_EQ(empty.outcomes,0U);CHECK_EQ(empty.fault_updates,0U);CHECK_EQ(core.canonical_state(),state);
}
TEST_CASE(PUMP_fault_commit_has_priority_and_failure_does_not_consume_pending_evidence){
    const auto c=example::quote_runner_config();CoreLoop core(c.core);core.step(ReferenceMark{500},0);LocalAdapterSession session(core,{c.peer,4,1});
    for(int i=0;i<3;++i)CHECK_EQ(session.submit(request(core,Side::Buy,499-i),static_cast<LogicalTime>(i+1)).dispatch,Error::None);
    session.finish();core.fail_next_commit_for_test();const auto failed=session.pump(4,1);
    CHECK_EQ(failed.error,Error::InjectedFailure);CHECK_EQ(failed.outcomes,0U);CHECK_EQ(core.state().runtime_fault,RuntimeFaultState{});
    for(const auto& [id,order]:core.state().orders){(void)id;CHECK_EQ(order.execution(),ExecutionState::Created);}
    const auto retried=session.pump(5,1);CHECK_EQ(retried.error,Error::Halted);CHECK_EQ(retried.fault_updates,1U);CHECK_EQ(retried.outcomes,1U);
    CHECK(retried.ingress_fault);CHECK_EQ(retried.ingress_fault->kind,LocalIngressFaultKind::DeliveryFull);
    CHECK(core.state().unknown_exposure);CHECK_EQ(core.state().mode,CoreMode::ConflictHalted);CHECK(core.invariant());
}
TEST_CASE(PUMP_failed_report_stops_turn_records_fault_and_requires_explicit_retry){
    const auto c=example::quote_runner_config();CoreLoop core(c.core);core.step(ReferenceMark{500},0);LocalAdapterSession session(core,{c.peer});
    const auto first=session.submit(request(core),1),second=session.submit(request(core,Side::Buy,498),2);const auto& query=session.finish();core.fail_next_commit_for_test();
    const auto failed=session.pump(3,8);CHECK_EQ(failed.error,Error::InjectedFailure);CHECK_EQ(failed.outcomes,1U);CHECK_EQ(failed.fault_updates,1U);CHECK_EQ(failed.retained_reports,1U);
    CHECK_EQ(core.state().mode,CoreMode::ConflictHalted);CHECK_EQ(core.state().orders.at(*second.core.order).execution(),ExecutionState::Created);
    const auto state=core.canonical_state();const auto blocked=session.pump(4,8);CHECK_EQ(blocked.error,Error::Blocked);CHECK_EQ(blocked.outcomes,0U);CHECK_EQ(core.canonical_state(),state);
    CHECK_EQ(session.retry_reports(5),Error::None);CHECK_EQ(core.state().orders.at(*first.core.order).execution(),ExecutionState::Working);
    const auto next=session.pump(6,8);CHECK_EQ(next.error,Error::None);CHECK_EQ(next.outcomes,1U);
    CHECK_EQ(compare_local_query_with_core(query,query.snapshot->query,c.peer,core).status,LocalQueryStatus::Complete);CHECK(!session.gate_snapshot().open);
}
TEST_CASE(PUMP_invalid_budget_and_foreign_owner_cannot_advance_core){
    const auto c=example::quote_runner_config();CoreLoop core(c.core);LocalAdapterSession session(core,{c.peer});const auto before=core.canonical_state();
    CHECK_EQ(session.pump(1,0).error,Error::InvalidInput);CHECK_EQ(session.pump(1,65).error,Error::InvalidInput);
    auto foreign=std::async(std::launch::async,[&]{try{session.pump(1,1);}catch(const std::logic_error&){return true;}return false;});
    CHECK(foreign.get());CHECK_EQ(core.canonical_state(),before);session.finish();
}
TEST_CASE(ADAPTER_heartbeat_is_enabled_and_invalid_timeout_does_not_leak_core_lease){
    const auto c=example::quote_runner_config();CoreLoop core(c.core);LocalAdapterConfig config{c.peer};config.heartbeat_ms=0;
    CHECK_THROWS((LocalAdapterSession(core,config)),std::invalid_argument);config.heartbeat_ms=60001;CHECK_THROWS((LocalAdapterSession(core,config)),std::invalid_argument);
    LocalAdapterSession session(core,{c.peer});CHECK(session.gate_snapshot().heartbeat_enabled);CHECK(session.finish().snapshot->orders.empty());
}

TEST_CASE(ADAPTER_worker_exception_propagates_and_repeated_finish_keeps_same_failure){
    const auto c=example::quote_runner_config();CoreLoop core(c.core);auto peer=c.peer;peer.model_epoch=0;
    LocalAdapterSession session(core,{peer});session.start();
    CHECK_THROWS(session.finish(),std::invalid_argument);
    CHECK(!session.gate_snapshot().open);CHECK(session.gate_snapshot().quiesced);CHECK(session.wake_snapshot().closed);
    CHECK_THROWS(session.finish(),std::invalid_argument);CHECK_THROWS(session.start(),std::logic_error);
    const auto fault=session.sync_faults(1);CHECK_EQ(fault.error,Error::None);CHECK(fault.applied);
    CHECK(core.state().unknown_exposure);CHECK_EQ(core.state().mode,CoreMode::ConflictHalted);CHECK(core.invariant());
}
TEST_CASE(ADAPTER_finish_is_idempotent_and_destructor_releases_core_lease){
    const auto c=example::quote_runner_config();CoreLoop core(c.core);
    {LocalAdapterSession session(core,{c.peer});session.start();const auto& first=session.finish();const auto& second=session.finish();
        CHECK(&first==&second);CHECK(first.snapshot);CHECK(session.wake_snapshot().closed);CHECK(session.gate_snapshot().quiesced);}
    {LocalAdapterSession session(core,{c.peer});session.start();}
    LocalAdapterSession replacement(core,{c.peer});const auto& query=replacement.finish();CHECK(query.snapshot);CHECK(query.snapshot->orders.empty());
}

TEST_CASE(ADAPTER_ingress_snapshot_requires_owner_while_gate_snapshot_is_shared_safe){
    const auto c=example::quote_runner_config();CoreLoop core(c.core);CHECK_EQ(core.step(ReferenceMark{500},0).error,Error::None);
    LocalAdapterSession session(core,{c.peer});
    auto foreign_ingress=std::async(std::launch::async,[&]{
        try{(void)session.ingress_snapshot();}catch(const std::logic_error&){return true;}return false;});
    CHECK(foreign_ingress.get());
    auto foreign_gate=std::async(std::launch::async,[&]{return session.gate_snapshot().heartbeat_enabled;});
    CHECK(foreign_gate.get());
    const auto ingress=session.ingress_snapshot();CHECK_EQ(ingress.expected_sequence,1U);CHECK(!ingress.first_fault);
    session.finish();
}
TEST_CASE(ADAPTER_ingress_normal_sequence_is_contiguous_through_checked_receive){
    const auto c=example::quote_runner_config();CoreLoop core(c.core);CHECK_EQ(core.step(ReferenceMark{500},0).error,Error::None);
    LocalAdapterSession session(core,{c.peer});
    for(int i=0;i<3;++i)CHECK_EQ(session.submit(request(core,Side::Buy,499-i),static_cast<LogicalTime>(i+1)).dispatch,Error::None);
    const auto& query=session.finish();CHECK(query.snapshot);
    std::vector<std::uint64_t> sequences;
    for(;;){auto received=session.receive();if(received.queue!=QueueResult::Success)break;CHECK(received.value);CHECK(!received.fault);sequences.push_back(received.value->ingress.sequence);}
    CHECK_EQ(sequences.size(),3U);for(std::size_t i=0;i<sequences.size();++i)CHECK_EQ(sequences[i],i+1);
    const auto ingress=session.ingress_snapshot();CHECK_EQ(ingress.expected_sequence,4U);CHECK_EQ(ingress.last_assigned_sequence,3U);CHECK(!ingress.first_fault);
    CHECK((session.gate_snapshot().reasons&static_cast<std::uint32_t>(LocalGateReason::ReportLoss))==0);
}
TEST_CASE(ADAPTER_ingress_delivery_full_records_first_missing_and_blocks_core_application){
    const auto c=example::quote_runner_config();CoreLoop core(c.core);CHECK_EQ(core.step(ReferenceMark{500},0).error,Error::None);LocalAdapterConfig config{c.peer,4,1};
    LocalAdapterSession session(core,config);
    for(int i=0;i<3;++i)CHECK_EQ(session.submit(request(core,Side::Buy,499-i),static_cast<LogicalTime>(i+1)).dispatch,Error::None);
    const auto& query=session.finish();CHECK(query.snapshot);
    auto first=session.receive();CHECK_EQ(first.queue,QueueResult::Success);CHECK(first.value);CHECK_EQ(first.value->ingress.sequence,1U);
    auto missing=session.receive();CHECK_EQ(missing.queue,QueueResult::Empty);CHECK(!missing.value);CHECK(missing.fault);
    CHECK_EQ(missing.fault->kind,LocalIngressFaultKind::DeliveryFull);CHECK_EQ(missing.fault->first_missing_sequence,2U);CHECK_EQ(missing.fault->missing_count,1U);
    CHECK(missing.fault->delivery_stopped);CHECK(!session.gate_snapshot().open);
    const auto ingress=session.ingress_snapshot();CHECK_EQ(ingress.last_assigned_sequence,2U);CHECK_EQ(ingress.first_undelivered_sequence,2U);CHECK(ingress.first_fault);
    const auto fault=session.sync_faults(4);CHECK_EQ(fault.error,Error::None);CHECK(fault.applied);
    CHECK_EQ(core.state().mode,CoreMode::ConflictHalted);CHECK(core.state().unknown_exposure);
    CHECK(core.state().runtime_fault.loss_generation>=1);CHECK(core.invariant());
    for(const auto& [id,order]:core.state().orders){(void)id;CHECK_EQ(order.parts().held()+order.parts().booked,1);}
}
TEST_CASE(ADAPTER_ingress_new_session_generation_restarts_at_one){
    const auto c=example::quote_runner_config();CoreLoop core(c.core);CHECK_EQ(core.step(ReferenceMark{500},0).error,Error::None);
    {LocalAdapterSession first(core,{c.peer});CHECK(first.finish().snapshot);}
    LocalAdapterConfig config{c.peer};config.session_generation=2;
    LocalAdapterSession second(core,config);static_cast<void>(second);
    const auto sent=second.submit(request(core),2);CHECK_EQ(sent.dispatch,Error::None);
    const auto& query=second.finish();CHECK(query.snapshot);
    auto received=second.receive();CHECK_EQ(received.queue,QueueResult::Success);CHECK(received.value);CHECK_EQ(received.value->ingress.session.generation,2U);CHECK_EQ(received.value->ingress.sequence,1U);
    const auto ingress=second.ingress_snapshot();CHECK_EQ(ingress.expected_sequence,2U);CHECK(!ingress.first_fault);
}
TEST_CASE(ADAPTER_ingress_concurrent_production_and_finish_remains_contiguous){
    const auto c=example::quote_runner_config();CoreLoop core(c.core);CHECK_EQ(core.step(ReferenceMark{500},0).error,Error::None);LocalAdapterSession session(core,{c.peer});session.start();
    for(int i=0;i<8;++i)CHECK_EQ(session.submit(request(core,Side::Buy,499-i),static_cast<LogicalTime>(i+1)).dispatch,Error::None);
    const auto& query=session.finish();CHECK(query.snapshot);
    std::vector<std::uint64_t> sequences;
    for(;;){auto received=session.receive();if(received.queue!=QueueResult::Success)break;CHECK(received.value);CHECK(!received.fault);sequences.push_back(received.value->ingress.sequence);}
    CHECK_EQ(sequences.size(),8U);for(std::size_t i=0;i<sequences.size();++i)CHECK_EQ(sequences[i],i+1);
    CHECK(!session.ingress_snapshot().first_fault);CHECK(session.gate_snapshot().quiesced);
}

TEST_CASE(ADAPTER_ingress_immediate_duplicate_outcome_is_fenced_without_second_apply){
    const auto c=example::quote_runner_config();CoreLoop core(c.core);CHECK_EQ(core.step(ReferenceMark{500},0).error,Error::None);
    LocalAdapterSession session(core,{c.peer});const AdapterSessionId active{core.config().instance,1};
    LocalAdapterOutcome first{};first.ingress={active,1};LocalAdapterTestPeer::deliver(session,std::move(first));
    auto accepted=session.receive();CHECK_EQ(accepted.queue,QueueResult::Success);CHECK(accepted.value);CHECK_EQ(accepted.value->ingress.sequence,1U);
    LocalAdapterOutcome duplicate{};duplicate.ingress={active,1};LocalAdapterTestPeer::deliver(session,std::move(duplicate));
    auto fenced=session.receive();CHECK_EQ(fenced.queue,QueueResult::Success);CHECK(!fenced.value);CHECK(fenced.fault);
    CHECK_EQ(fenced.fault->kind,LocalIngressFaultKind::ImmediateDuplicate);CHECK(!session.gate_snapshot().open);
    CHECK_EQ(session.ingress_snapshot().last_accepted_sequence,1U);CHECK(session.ingress_snapshot().first_fault);
}
TEST_CASE(ADAPTER_ingress_wrong_session_outcome_is_fenced_before_core){
    const auto c=example::quote_runner_config();CoreLoop core(c.core);CHECK_EQ(core.step(ReferenceMark{500},0).error,Error::None);
    LocalAdapterSession session(core,{c.peer});LocalAdapterOutcome foreign{};foreign.ingress={{core.config().instance,2},1};
    LocalAdapterTestPeer::deliver(session,std::move(foreign));
    auto fenced=session.receive();CHECK_EQ(fenced.queue,QueueResult::Success);CHECK(!fenced.value);CHECK(fenced.fault);
    CHECK_EQ(fenced.fault->kind,LocalIngressFaultKind::WrongSession);CHECK_EQ(fenced.fault->source_session.generation,2U);
    CHECK(!session.gate_snapshot().open);CHECK_EQ(session.ingress_snapshot().last_accepted_sequence,0U);
}

TEST_CASE(ADAPTER_ingress_zero_session_generation_is_rejected_and_releases_lease){
    const auto c=example::quote_runner_config();CoreLoop core(c.core);LocalAdapterConfig bad{c.peer};bad.session_generation=0;
    CHECK_THROWS(LocalAdapterSession(core,bad),std::invalid_argument);
    LocalAdapterSession valid(core,{c.peer});CHECK(valid.finish().snapshot);
}

TEST_CASE(ADAPTER_ingress_counter_exhaustion_uses_counter_exhausted_gate_without_report_loss){
    const auto c=example::quote_runner_config();CoreLoop core(c.core);CHECK_EQ(core.step(ReferenceMark{500},0).error,Error::None);
    LocalAdapterSession session(core,{c.peer});
    LocalAdapterTestPeer::set_next_sequence(session,std::numeric_limits<std::uint64_t>::max());
    for(int i=0;i<2;++i)CHECK_EQ(session.submit(request(core,Side::Buy,499-i),static_cast<LogicalTime>(i+1)).dispatch,Error::None);
    session.start();const auto& query=session.finish();CHECK(query.snapshot);
    auto first=session.receive();CHECK_EQ(first.queue,QueueResult::Success);CHECK(first.value);CHECK_EQ(first.value->ingress.sequence,std::numeric_limits<std::uint64_t>::max());
    auto exhausted=session.receive();CHECK_EQ(exhausted.queue,QueueResult::Empty);CHECK(exhausted.fault);
    CHECK_EQ(exhausted.fault->kind,LocalIngressFaultKind::CounterExhausted);
    CHECK((session.gate_snapshot().reasons&static_cast<std::uint32_t>(LocalGateReason::CounterExhausted))!=0);
    const auto fault=session.sync_faults(3);CHECK_EQ(fault.error,Error::None);CHECK(fault.applied);
    CHECK_EQ(core.state().runtime_fault.reasons,static_cast<std::uint32_t>(LocalGateReason::CounterExhausted));
    CHECK_EQ(core.state().runtime_fault.loss_generation,0U);CHECK(!core.state().unknown_exposure);CHECK_EQ(core.state().mode,CoreMode::ConflictHalted);
}

TEST_CASE(ADAPTER_ingress_stale_outcome_is_fenced_before_core_without_history_storage){
    const auto c=example::quote_runner_config();CoreLoop core(c.core);CHECK_EQ(core.step(ReferenceMark{500},0).error,Error::None);
    LocalAdapterSession session(core,{c.peer});LocalAdapterTestPeer::set_next_sequence(session,5);
    LocalAdapterOutcome stale{};stale.ingress={{core.config().instance,1},3};LocalAdapterTestPeer::deliver(session,std::move(stale));
    auto fenced=session.receive();CHECK_EQ(fenced.queue,QueueResult::Success);CHECK(!fenced.value);CHECK(fenced.fault);
    CHECK_EQ(fenced.fault->kind,LocalIngressFaultKind::StaleOrDuplicate);CHECK_EQ(fenced.fault->first_missing_sequence,0U);
    CHECK_EQ(session.ingress_snapshot().last_accepted_sequence,4U);CHECK(!session.gate_snapshot().open);
}

TEST_CASE(ADAPTER_ingress_abnormal_report_close_is_not_normal_completion){
    const auto c=example::quote_runner_config();CoreLoop core(c.core);CHECK_EQ(core.step(ReferenceMark{500},0).error,Error::None);
    LocalAdapterSession session(core,{c.peer});LocalAdapterTestPeer::close_reports(session);
    LocalAdapterOutcome outcome{};const auto error=LocalAdapterTestPeer::deliver_outcome(session,std::move(outcome));
    CHECK_EQ(error,Error::Halted);CHECK(!session.gate_snapshot().open);
    CHECK((session.gate_snapshot().reasons&static_cast<std::uint32_t>(LocalGateReason::ReportLoss))!=0);
    CHECK(session.ingress_snapshot().delivery_stopped);CHECK(!session.ingress_snapshot().first_fault);
}
