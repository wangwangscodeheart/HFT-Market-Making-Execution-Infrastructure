#include "test.hpp"
#include "p03/local_adapter_session.hpp"
#include <limits>

using namespace p03;

namespace {
AdapterSessionId session(std::uint64_t generation=1){return {1,generation};}
AdapterIngressEnvelope envelope(std::uint64_t sequence,std::uint64_t generation=1){return {session(generation),sequence};}
}

TEST_CASE(INGRESS_normal_sequence_is_accepted_and_advances_expected){
    LocalIngressTracker tracker(session());
    for(std::uint64_t sequence=1;sequence<=3;++sequence){
        const auto observation=tracker.observe(envelope(sequence),sequence);
        CHECK(observation.accepted);CHECK_EQ(observation.kind,LocalIngressFaultKind::Accepted);
    }
    const auto snapshot=tracker.snapshot();CHECK_EQ(snapshot.expected_sequence,4U);CHECK_EQ(snapshot.last_accepted_sequence,3U);
    CHECK(!snapshot.first_fault);CHECK(!snapshot.exhausted);
}
TEST_CASE(INGRESS_single_missing_sequence_records_first_gap_without_history){
    LocalIngressTracker tracker(session());CHECK(tracker.observe(envelope(1),1).accepted);
    const auto observation=tracker.observe(envelope(3),2);CHECK(!observation.accepted);CHECK_EQ(observation.kind,LocalIngressFaultKind::Gap);
    const auto snapshot=tracker.snapshot();CHECK(snapshot.first_fault);CHECK_EQ(snapshot.first_fault->kind,LocalIngressFaultKind::Gap);
    CHECK_EQ(snapshot.first_fault->expected_sequence,2U);CHECK_EQ(snapshot.first_fault->observed_sequence,3U);
    CHECK_EQ(snapshot.first_fault->first_missing_sequence,2U);CHECK_EQ(snapshot.first_fault->last_missing_sequence,2U);
    CHECK_EQ(snapshot.first_fault->missing_count,1U);CHECK(snapshot.first_fault->range_known);CHECK(snapshot.first_fault->delivery_stopped);
}
TEST_CASE(INGRESS_multiple_missing_sequences_are_counted_and_saturated){
    LocalIngressTracker tracker(session());CHECK(tracker.observe(envelope(1),1).accepted);
    CHECK_EQ(tracker.observe(envelope(5),2).kind,LocalIngressFaultKind::Gap);
    auto fault=tracker.snapshot().first_fault;CHECK(fault);CHECK_EQ(fault->first_missing_sequence,2U);
    CHECK_EQ(fault->last_missing_sequence,4U);CHECK_EQ(fault->missing_count,3U);
    LocalIngressTracker huge(session());CHECK(huge.observe(envelope(1),1).accepted);
    CHECK_EQ(huge.observe(envelope(std::numeric_limits<std::uint64_t>::max()),2).kind,LocalIngressFaultKind::Gap);
    fault=huge.snapshot().first_fault;CHECK(fault);CHECK_EQ(fault->missing_count,std::numeric_limits<std::uint64_t>::max()-2);
}
TEST_CASE(INGRESS_immediate_duplicate_is_a_fault_and_does_not_restart_sequence){
    LocalIngressTracker tracker(session());CHECK(tracker.observe(envelope(1),1).accepted);CHECK(tracker.observe(envelope(2),2).accepted);
    const auto observation=tracker.observe(envelope(2),3);CHECK(!observation.accepted);CHECK_EQ(observation.kind,LocalIngressFaultKind::ImmediateDuplicate);
    const auto snapshot=tracker.snapshot();CHECK_EQ(snapshot.expected_sequence,3U);CHECK_EQ(snapshot.last_accepted_sequence,2U);
    CHECK(snapshot.first_fault);CHECK_EQ(snapshot.first_fault->kind,LocalIngressFaultKind::ImmediateDuplicate);
}
TEST_CASE(INGRESS_stale_and_out_of_order_sequence_is_a_fault){
    LocalIngressTracker tracker(session(),5); // last accepted = 4
    const auto observation=tracker.observe(envelope(3),1);CHECK(!observation.accepted);
    CHECK_EQ(observation.kind,LocalIngressFaultKind::StaleOrDuplicate);
    CHECK_EQ(tracker.snapshot().first_fault->kind,LocalIngressFaultKind::StaleOrDuplicate);
}
TEST_CASE(INGRESS_invalid_zero_and_wrong_session_are_distinct_faults){
    LocalIngressTracker tracker(session());CHECK_EQ(tracker.observe(envelope(0),1).kind,LocalIngressFaultKind::InvalidSequence);
    LocalIngressTracker other(session());const auto observation=other.observe(envelope(1,2),1);
    CHECK(!observation.accepted);CHECK_EQ(observation.kind,LocalIngressFaultKind::WrongSession);
    CHECK_EQ(other.snapshot().first_fault->source_session, session(2));
}
TEST_CASE(INGRESS_new_session_starts_at_one_without_reusing_old_expected){
    LocalIngressTracker old_session(session(1));CHECK(old_session.observe(envelope(1),1).accepted);CHECK(old_session.observe(envelope(2),2).accepted);
    LocalIngressTracker new_session(session(2));const auto observation=new_session.observe(envelope(1,2),3);
    CHECK(observation.accepted);CHECK_EQ(new_session.snapshot().last_accepted_sequence,1U);
    CHECK_EQ(old_session.observe(envelope(1,2),4).kind,LocalIngressFaultKind::WrongSession);
}
TEST_CASE(INGRESS_counter_near_max_does_not_wrap){
    const auto maximum=std::numeric_limits<std::uint64_t>::max();
    LocalIngressTracker tracker(session(),maximum-1);
    CHECK(tracker.observe(envelope(maximum-1),1).accepted);
    CHECK(tracker.observe(envelope(maximum),2).accepted);
    CHECK(tracker.snapshot().exhausted);
    CHECK_EQ(tracker.observe(envelope(maximum-1),3).kind,LocalIngressFaultKind::CounterExhausted);
    CHECK_EQ(tracker.snapshot().first_fault->kind,LocalIngressFaultKind::CounterExhausted);
}
TEST_CASE(INGRESS_delivery_failure_preserves_exact_first_undelivered_sequence){
    LocalIngressTracker tracker(session());CHECK(tracker.observe(envelope(1),1).accepted);CHECK(tracker.observe(envelope(2),2).accepted);
    tracker.record_delivery_failure(3,3,4);
    const auto snapshot=tracker.snapshot();CHECK(snapshot.first_fault);CHECK_EQ(snapshot.first_fault->kind,LocalIngressFaultKind::DeliveryFull);
    CHECK_EQ(snapshot.first_fault->first_missing_sequence,3U);CHECK_EQ(snapshot.first_fault->last_missing_sequence,3U);
    CHECK_EQ(snapshot.first_fault->missing_count,1U);CHECK(snapshot.first_fault->delivery_stopped);
}
TEST_CASE(INGRESS_first_fault_is_immutable_and_later_faults_only_saturate_count_and_time){
    LocalIngressTracker tracker(session());CHECK(tracker.observe(envelope(1),1).accepted);
    CHECK_EQ(tracker.observe(envelope(3),2).kind,LocalIngressFaultKind::Gap);
    CHECK_EQ(tracker.observe(envelope(4),3).kind,LocalIngressFaultKind::Gap);
    const auto snapshot=tracker.snapshot();CHECK(snapshot.first_fault);CHECK_EQ(snapshot.first_fault->first_missing_sequence,2U);
    CHECK_EQ(snapshot.first_fault->missing_count,1U);CHECK_EQ(snapshot.first_fault->fault_count,2U);CHECK_EQ(snapshot.first_fault->last_observed_at,3U);
}
