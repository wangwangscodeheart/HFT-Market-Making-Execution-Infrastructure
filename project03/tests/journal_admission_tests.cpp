#include "test.hpp"
#include "p03/journal_admission.hpp"
#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <latch>
#include <limits>
#include <mutex>
#include <thread>
#include <utility>
#include <vector>

using namespace p03;
namespace {
JournalIdentity identity(){return {{"c3b.test.journal"},{1}};}
JournalFileHeader header(){return {{"c3b.test.journal"},{1},journal_max_record_payload,journal_max_batch_bytes};}
JournalBatch make_batch(std::uint64_t sequence=1,std::uint64_t batch_no=1,
    std::uint64_t previous=0,std::size_t record_capacity=1){
    JournalBatch batch;batch.writer=identity();batch.batch={batch_no};batch.previous_last={previous};
    batch.records.reserve(record_capacity);
    batch.records.push_back({JournalRecordType::TxInput,1,{sequence},
        std::vector<std::byte>(4,std::byte{1})});
    return batch;
}
JournalAdmissionConfig config(std::size_t capacity=4,std::size_t wire=1U<<20,
    std::size_t memory=1U<<20){
    return {header(),identity(),capacity,wire,memory};
}
bool same_batch(const JournalBatch& a,const JournalBatch& b){
    if(a.writer!=b.writer || a.batch!=b.batch || a.previous_last!=b.previous_last ||
       a.records.size()!=b.records.size())return false;
    for(std::size_t i=0;i<a.records.size();++i){
        if(a.records[i].type!=b.records[i].type || a.records[i].sequence!=b.records[i].sequence ||
           a.records[i].payload!=b.records[i].payload)return false;
    }
    return true;
}
std::size_t wire_bytes(const JournalBatch& batch){
    const auto encoded=encode_journal_batch(batch,header());
    return encoded.bytes.size();
}
}
namespace p03 {
struct JournalAdmissionTestPeer {
    static void seed(JournalAdmissionQueue& queue,std::uint64_t produced,JournalBatchNumber next){
        std::lock_guard lock(queue.mutex_);
        queue.produced_sequence_=produced;
        queue.next_batch_=next;
    }
};
}
TEST_CASE(JOURNAL_ADMISSION_first_batch_and_budget_release){
    JournalAdmissionQueue queue(config());
    const auto result=queue.admit(make_batch());
    CHECK_EQ(result.error,JournalAdmissionError::None);
    CHECK(result.accepted);
    CHECK(result.boundary_consumed);
    CHECK(!result.rejected);
    CHECK_EQ(result.produced_sequence,1U);
    auto snapshot=queue.snapshot();
    CHECK_EQ(snapshot.produced_sequence,1U);
    CHECK_EQ(snapshot.next_batch.value,2U);
    CHECK_EQ(snapshot.queued_batches,1U);
    CHECK(snapshot.queued_wire_bytes>0);
    CHECK(snapshot.queued_memory_bytes>0);
    auto taken=queue.try_take();
    CHECK_EQ(taken.result,QueueResult::Success);
    CHECK(taken.value);
    snapshot=queue.snapshot();
    CHECK_EQ(snapshot.queued_batches,0U);
    CHECK_EQ(snapshot.in_flight_batches,1U);
    CHECK(snapshot.queued_wire_bytes==0);
    CHECK(snapshot.in_flight_wire_bytes>0);
    CHECK(queue.complete(std::move(*taken.value)));
    snapshot=queue.snapshot();
    CHECK_EQ(snapshot.in_flight_batches,0U);
    CHECK_EQ(snapshot.in_flight_wire_bytes,0U);
    CHECK_EQ(snapshot.in_flight_memory_bytes,0U);
}
TEST_CASE(JOURNAL_ADMISSION_sequential_batches_are_contiguous){
    JournalAdmissionQueue queue(config(8));
    CHECK_EQ(queue.admit(make_batch(1,1,0)).error,JournalAdmissionError::None);
    CHECK_EQ(queue.admit(make_batch(2,2,1)).error,JournalAdmissionError::None);
    CHECK_EQ(queue.admit(make_batch(3,3,2)).error,JournalAdmissionError::None);
    const auto snapshot=queue.snapshot();
    CHECK_EQ(snapshot.produced_sequence,3U);
    CHECK_EQ(snapshot.next_batch.value,4U);
    CHECK_EQ(snapshot.queued_batches,3U);
    CHECK_EQ(snapshot.accepted_count,3U);
}
TEST_CASE(JOURNAL_ADMISSION_queue_full_preserves_batch_and_boundary){
    JournalAdmissionQueue queue(config(1));
    CHECK_EQ(queue.admit(make_batch(1,1,0)).error,JournalAdmissionError::None);
    auto result=queue.admit(make_batch(2,2,1));
    CHECK_EQ(result.error,JournalAdmissionError::QueueFull);
    CHECK(!result.accepted);
    CHECK(!result.boundary_consumed);
    CHECK(result.retryable);
    CHECK(result.rejected);
    CHECK(same_batch(result.rejected->batch,make_batch(2,2,1)));
    CHECK_EQ(queue.snapshot().produced_sequence,1U);
    CHECK_EQ(queue.snapshot().next_batch.value,2U);
    auto taken=queue.try_take();
    CHECK_EQ(taken.result,QueueResult::Success);
    CHECK(queue.complete(std::move(*taken.value)));
    auto retried=queue.admit(std::move(result.rejected->batch));
    CHECK_EQ(retried.error,JournalAdmissionError::None);
    CHECK_EQ(retried.produced_sequence,2U);
    CHECK_EQ(queue.snapshot().next_batch.value,3U);
}
TEST_CASE(JOURNAL_ADMISSION_wire_budget_exact_and_over){
    const auto exact=wire_bytes(make_batch());
    JournalAdmissionQueue exact_queue(config(2,exact,1U<<20));
    CHECK_EQ(exact_queue.admit(make_batch()).error,JournalAdmissionError::None);
    JournalAdmissionQueue over_queue(config(2,exact-1,1U<<20));
    const auto over=over_queue.admit(make_batch());
    CHECK_EQ(over.error,JournalAdmissionError::CapacityExceeded);
    CHECK(over.retryable);
    CHECK(over.rejected);
    CHECK_EQ(over.produced_sequence,0U);
    CHECK(!over.boundary_consumed);
}
TEST_CASE(JOURNAL_ADMISSION_memory_budget_rejects_vector_slack){
    JournalAdmissionQueue normal(config(2,1U<<20,4096));
    CHECK_EQ(normal.admit(make_batch()).error,JournalAdmissionError::None);
    JournalAdmissionQueue slack(config(2,1U<<20,4096));
    const auto result=slack.admit(make_batch(1,1,0,1000));
    CHECK_EQ(result.error,JournalAdmissionError::CapacityExceeded);
    CHECK(result.rejected);
    CHECK_EQ(slack.snapshot().produced_sequence,0U);
}
TEST_CASE(JOURNAL_ADMISSION_close_rejects_and_drains){
    JournalAdmissionQueue queue(config(2));
    CHECK_EQ(queue.admit(make_batch(1,1,0)).error,JournalAdmissionError::None);
    queue.close();
    queue.close();
    const auto rejected=queue.admit(make_batch(2,2,1));
    CHECK_EQ(rejected.error,JournalAdmissionError::Stopped);
    CHECK(!rejected.retryable);
    CHECK(rejected.rejected);
    CHECK_EQ(queue.snapshot().produced_sequence,1U);
    CHECK(queue.snapshot().closed);
    auto taken=queue.try_take();
    CHECK_EQ(taken.result,QueueResult::Success);
    CHECK(queue.complete(std::move(*taken.value)));
    CHECK_EQ(queue.try_take().result,QueueResult::Closed);
}
TEST_CASE(JOURNAL_ADMISSION_wrong_writer_poisons_without_boundary){
    JournalAdmissionQueue queue(config());
    auto batch=make_batch();
    batch.writer={{"other.journal"},{1}};
    const auto result=queue.admit(std::move(batch));
    CHECK_EQ(result.error,JournalAdmissionError::WrongWriter);
    CHECK(!result.accepted);
    CHECK(!result.boundary_consumed);
    CHECK_EQ(result.produced_sequence,0U);
    CHECK(queue.snapshot().poisoned);
    CHECK_EQ(queue.admit(make_batch(1,1,0)).error,JournalAdmissionError::Poisoned);
}
TEST_CASE(JOURNAL_ADMISSION_sequence_gap_poisons_without_boundary){
    JournalAdmissionQueue queue(config());
    const auto result=queue.admit(make_batch(2,2,1));
    CHECK_EQ(result.error,JournalAdmissionError::SequenceMismatch);
    CHECK(!result.boundary_consumed);
    CHECK_EQ(result.produced_sequence,0U);
    CHECK(queue.snapshot().poisoned);
    CHECK_EQ(queue.snapshot().queued_batches,0U);
}
TEST_CASE(JOURNAL_ADMISSION_sequence_max_exhausts_without_wrap){
    JournalAdmissionQueue queue(config());
    const auto maximum=std::numeric_limits<std::uint64_t>::max();
    JournalAdmissionTestPeer::seed(queue,maximum-1,JournalBatchNumber{1});
    const auto result=queue.admit(make_batch(maximum,1,maximum-1));
    CHECK_EQ(result.error,JournalAdmissionError::None);
    CHECK(result.accepted);
    CHECK_EQ(result.produced_sequence,maximum);
    auto snapshot=queue.snapshot();
    CHECK(snapshot.counter_exhausted);
    CHECK(!snapshot.accepting);
    CHECK_EQ(snapshot.next_batch.value,0U);
    CHECK_EQ(queue.admit(make_batch(1,1,maximum)).error,JournalAdmissionError::CounterExhausted);
}
TEST_CASE(JOURNAL_ADMISSION_batch_no_max_exhausts_without_wrap){
    JournalAdmissionQueue queue(config());
    const auto maximum=std::numeric_limits<std::uint64_t>::max();
    JournalAdmissionTestPeer::seed(queue,0,JournalBatchNumber{maximum});
    const auto result=queue.admit(make_batch(1,maximum,0));
    CHECK_EQ(result.error,JournalAdmissionError::None);
    CHECK(result.accepted);
    CHECK(queue.snapshot().counter_exhausted);
    CHECK_EQ(queue.admit(make_batch(2,1,1)).error,JournalAdmissionError::CounterExhausted);
}

TEST_CASE(JOURNAL_ADMISSION_close_first_rejects_without_boundary){
    JournalAdmissionQueue queue(config());
    queue.close();
    const auto result=queue.admit(make_batch());
    CHECK_EQ(result.error,JournalAdmissionError::Stopped);
    CHECK(!result.accepted);
    CHECK(!result.boundary_consumed);
    CHECK(!result.retryable);
    CHECK(result.rejected);
    CHECK(same_batch(result.rejected->batch,make_batch()));
    CHECK_EQ(queue.snapshot().produced_sequence,0U);
    CHECK_EQ(queue.snapshot().queued_batches,0U);
    queue.close();
}
TEST_CASE(JOURNAL_ADMISSION_multiple_inflight_complete_out_of_order){
    JournalAdmissionQueue queue(config(4));
    CHECK_EQ(queue.admit(make_batch(1,1,0)).error,JournalAdmissionError::None);
    CHECK_EQ(queue.admit(make_batch(2,2,1)).error,JournalAdmissionError::None);
    auto a=queue.try_take();
    auto b=queue.try_take();
    CHECK_EQ(a.result,QueueResult::Success);
    CHECK_EQ(b.result,QueueResult::Success);
    CHECK_EQ(queue.snapshot().in_flight_batches,2U);
    CHECK(queue.complete(std::move(*b.value)));
    CHECK(queue.complete(std::move(*a.value)));
    const auto snapshot=queue.snapshot();
    CHECK_EQ(snapshot.in_flight_batches,0U);
    CHECK_EQ(snapshot.in_flight_wire_bytes,0U);
    CHECK_EQ(snapshot.in_flight_memory_bytes,0U);
    CHECK(!snapshot.poisoned);
}
TEST_CASE(JOURNAL_ADMISSION_double_complete_does_not_release_other_budget){
    JournalAdmissionQueue queue(config(4));
    CHECK_EQ(queue.admit(make_batch(1,1,0)).error,JournalAdmissionError::None);
    CHECK_EQ(queue.admit(make_batch(2,2,1)).error,JournalAdmissionError::None);
    auto a=queue.try_take();
    auto b=queue.try_take();
    CHECK(queue.complete(std::move(*a.value)));
    const auto after_first=queue.snapshot();
    CHECK_EQ(after_first.in_flight_batches,1U);
    CHECK(!queue.complete(std::move(*a.value)));
    const auto after_double=queue.snapshot();
    CHECK(after_double.poisoned);
    CHECK_EQ(after_double.in_flight_batches,1U);
    CHECK_EQ(after_double.in_flight_wire_bytes,after_first.in_flight_wire_bytes);
    CHECK_EQ(after_double.in_flight_memory_bytes,after_first.in_flight_memory_bytes);
    CHECK(queue.complete(std::move(*b.value)));
    CHECK_EQ(queue.snapshot().in_flight_batches,0U);
}
TEST_CASE(JOURNAL_ADMISSION_forged_complete_is_rejected){
    JournalAdmissionQueue queue(config(2));
    CHECK_EQ(queue.admit(make_batch(1,1,0)).error,JournalAdmissionError::None);
    auto a=queue.try_take();
    const auto before=queue.snapshot();
    JournalQueuedBatch forged{make_batch(2,2,1),0,0,999};
    CHECK(!queue.complete(std::move(forged)));
    const auto after=queue.snapshot();
    CHECK(after.poisoned);
    CHECK_EQ(after.in_flight_batches,1U);
    CHECK_EQ(after.in_flight_wire_bytes,before.in_flight_wire_bytes);
    CHECK(queue.complete(std::move(*a.value)));
    CHECK_EQ(queue.snapshot().in_flight_batches,0U);
}
TEST_CASE(JOURNAL_ADMISSION_close_keeps_inflight_budget_until_complete){
    JournalAdmissionQueue queue(config(2));
    CHECK_EQ(queue.admit(make_batch()).error,JournalAdmissionError::None);
    auto a=queue.try_take();
    const auto before=queue.snapshot();
    CHECK(before.in_flight_batches==1);
    queue.close();
    const auto closed=queue.snapshot();
    CHECK(closed.closed);
    CHECK_EQ(closed.in_flight_batches,1U);
    CHECK_EQ(closed.in_flight_wire_bytes,before.in_flight_wire_bytes);
    CHECK(queue.complete(std::move(*a.value)));
    CHECK_EQ(queue.snapshot().in_flight_batches,0U);
}
TEST_CASE(JOURNAL_ADMISSION_close_and_admit_latch_interleaving){
    for(int iteration=0;iteration<8;++iteration){
        JournalAdmissionQueue queue(config(1));
        std::latch gate{2};
        JournalAdmissionError error=JournalAdmissionError::InternalFailure;
        std::thread producer([&]{
            gate.arrive_and_wait();
            error=queue.admit(make_batch()).error;
        });
        gate.arrive_and_wait();
        queue.close();
        producer.join();
        CHECK(error==JournalAdmissionError::None || error==JournalAdmissionError::Stopped);
        const auto snapshot=queue.snapshot();
        if(error==JournalAdmissionError::None){
            CHECK_EQ(snapshot.produced_sequence,1U);
            CHECK_EQ(snapshot.queued_batches,1U);
            auto taken=queue.try_take();
            CHECK_EQ(taken.result,QueueResult::Success);
            CHECK(queue.complete(std::move(*taken.value)));
        }else{
            CHECK_EQ(snapshot.produced_sequence,0U);
            CHECK_EQ(snapshot.queued_batches,0U);
        }
    }
}
