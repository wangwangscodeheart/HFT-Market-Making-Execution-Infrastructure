#include "test.hpp"
#include "p03/journal_writer.hpp"
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <span>
#include <stdexcept>
#include <utility>
#include <vector>

using namespace p03;
namespace p03 { struct JournalWriterTestPeer { static void prime(JournalWriter& writer,JournalBatchNumber next,JournalSequence written,std::optional<JournalBatchBoundary> last={}){writer.next_batch_=next;writer.written_sequence_=written.value;writer.last_written_=std::move(last);} }; }

namespace {
JournalIdentity identity(){return {{"fixture.journal"}, {1}};}
JournalFileHeader header(){return {{"fixture.journal"},{1},journal_max_record_payload,journal_max_batch_bytes};}
JournalBatch batch(std::vector<std::uint64_t> sequences,std::uint64_t batch_no=1,std::uint64_t previous=0){
    JournalBatch result;result.writer=identity();result.batch={batch_no};result.previous_last={previous};
    for(const auto sequence:sequences)result.records.push_back({JournalRecordType::TxInput,1,{sequence},std::vector<std::byte>(4,std::byte{1})});
    return result;
}
struct FakeSink:JournalSink {
    std::vector<std::byte> bytes;
    std::size_t chunk{static_cast<std::size_t>(-1)};
    std::size_t zero_progress{};
    std::size_t fail_after{static_cast<std::size_t>(-1)};
    bool failed{};
    std::int32_t error{};
    std::size_t writes{};
    JournalWriteResult write(std::span<const std::byte> data) override {
        ++writes;
        if(failed)return {0,error,true};
        if(zero_progress!=0){--zero_progress;return {0,0,false};}
        if(bytes.size()>=fail_after)return {0,error,true};
        const auto remaining=fail_after-bytes.size();
        const auto count=std::min({data.size(),chunk,remaining});
        if(count==0)return {0,error,true};
        bytes.insert(bytes.end(),data.begin(),data.begin()+static_cast<std::ptrdiff_t>(count));
        return {count,0,false};
    }
};
struct SyncSink final : JournalSyncSink {
    std::size_t syncs{};
    JournalWriteResult write(std::span<const std::byte> data) override {return {data.size(),0,false};}
    JournalSyncResult sync() override {++syncs;return {true,0};}
    bool ready() const noexcept override {return true;}
};
}

TEST_CASE(JOURNAL_WRITER_append_writes_exact_batch_and_tracks_written_prefix){
    FakeSink sink;JournalWriter writer(sink,{identity(),3,header()});const auto source=batch({1,2,3});
    const auto result=writer.append(source);CHECK_EQ(result.error,JournalAppendError::None);CHECK(result.written);
    CHECK_EQ(result.boundary.last.value,3U);CHECK_EQ(result.produced_sequence,3U);CHECK_EQ(result.written_sequence,3U);
    const auto encoded=encode_journal_batch(source,header());CHECK_EQ(sink.bytes.size(),encoded.bytes.size());
    CHECK_EQ(writer.snapshot().written_sequence,3U);CHECK(writer.snapshot().last_written);
}
TEST_CASE(JOURNAL_WRITER_short_writes_are_retried_without_losing_bytes){
    FakeSink sink;sink.chunk=1;JournalWriter writer(sink,{identity(),3,header()});const auto source=batch({1,2});
    const auto result=writer.append(source);CHECK_EQ(result.error,JournalAppendError::None);CHECK(result.written);
    const auto expected=encode_journal_batch(source,header());CHECK_EQ(sink.bytes.size(),expected.bytes.size());
    CHECK_EQ(writer.snapshot().state,JournalWriterState::Healthy);CHECK_EQ(writer.snapshot().written_sequence,2U);
}
TEST_CASE(JOURNAL_WRITER_zero_progress_is_bounded_and_poisons_without_advancing_written_prefix){
    FakeSink sink;sink.zero_progress=100;JournalWriter writer(sink,{identity(),2,header()});
    const auto result=writer.append(batch({1}));CHECK_EQ(result.error,JournalAppendError::NoProgress);CHECK(!result.written);
    CHECK_EQ(writer.snapshot().state,JournalWriterState::Poisoned);CHECK_EQ(writer.snapshot().written_sequence,0U);
    CHECK(writer.snapshot().fault);CHECK_EQ(writer.snapshot().fault->error,JournalAppendError::NoProgress);
    CHECK_EQ(writer.append(batch({1},1,0)).error,JournalAppendError::Poisoned);
}
TEST_CASE(JOURNAL_WRITER_sink_failure_poisons_and_preserves_prior_written_prefix){
    FakeSink sink;sink.fail_after=journal_batch_header_size+5;JournalWriter writer(sink,{identity(),3,header()});
    const auto result=writer.append(batch({1}));CHECK_EQ(result.error,JournalAppendError::WriteFailed);CHECK(!result.written);
    CHECK_EQ(writer.snapshot().state,JournalWriterState::Poisoned);CHECK_EQ(writer.snapshot().written_sequence,0U);
    CHECK_EQ(writer.snapshot().produced_sequence,1U);CHECK(writer.snapshot().fault);CHECK(writer.snapshot().fault->io);
}
TEST_CASE(JOURNAL_WRITER_batch_writer_identity_and_sequence_are_contiguous){
    FakeSink sink;JournalWriter writer(sink,{identity(),3,header()});
    auto wrong_writer=batch({1});wrong_writer.writer.writer_epoch={2};CHECK_EQ(writer.append(wrong_writer).error,JournalAppendError::WrongWriter);
    CHECK_EQ(writer.snapshot().state,JournalWriterState::Poisoned);
    FakeSink sink2;JournalWriter second(sink2,{identity(),3,header()});
    CHECK_EQ(second.append(batch({1},2,0)).error,JournalAppendError::SequenceMismatch);
    CHECK_EQ(second.snapshot().state,JournalWriterState::Poisoned);
    FakeSink sink3;JournalWriter third(sink3,{identity(),3,header()});
    CHECK_EQ(third.append(batch({2},1,1)).error,JournalAppendError::SequenceMismatch);
    CHECK_EQ(third.snapshot().state,JournalWriterState::Poisoned);
}
TEST_CASE(JOURNAL_WRITER_multiple_batches_advance_boundaries_and_invalid_batch_poisons){
    FakeSink sink;JournalWriter writer(sink,{identity(),3,header()});
    CHECK_EQ(writer.append(batch({1,2})).error,JournalAppendError::None);
    CHECK_EQ(writer.append(batch({3},2,2)).error,JournalAppendError::None);
    CHECK_EQ(writer.snapshot().written_sequence,3U);CHECK_EQ(writer.snapshot().next_batch.value,3U);
    CHECK_EQ(writer.append(batch({5},3,3)).error,JournalAppendError::InvalidBatch);
    CHECK_EQ(writer.snapshot().state,JournalWriterState::Poisoned);
    CHECK_EQ(writer.snapshot().written_sequence,3U);
}
TEST_CASE(JOURNAL_WRITER_sink_contract_violation_poisons){
    struct BadSink:JournalSink {JournalWriteResult write(std::span<const std::byte> data) override {return {data.size()+1,0,false};}} bad;
    JournalWriter writer(bad,{identity(),3,header()});CHECK_EQ(writer.append(batch({1})).error,JournalAppendError::SinkContract);
    CHECK_EQ(writer.snapshot().state,JournalWriterState::Poisoned);
}
TEST_CASE(JOURNAL_WRITER_throwing_sink_poisons_without_reporting_written){
    struct ThrowingSink:JournalSink {
        std::size_t calls{};
        JournalWriteResult write(std::span<const std::byte>) override {++calls;throw std::runtime_error("sink threw");}
    } sink;
    JournalWriter writer(sink,{identity(),3,header()});const auto result=writer.append(batch({1}));
    CHECK_EQ(result.error,JournalAppendError::SinkException);CHECK(!result.written);CHECK_EQ(result.written_sequence,0U);
    CHECK_EQ(writer.snapshot().state,JournalWriterState::Poisoned);CHECK_EQ(writer.snapshot().produced_sequence,1U);
    CHECK(writer.snapshot().fault);CHECK(writer.snapshot().fault->io);CHECK_EQ(sink.calls,1U);
    CHECK_EQ(writer.append(batch({1},1,0)).error,JournalAppendError::Poisoned);
}
TEST_CASE(JOURNAL_WRITER_prewrite_identity_and_sequence_failures_leave_sink_empty_and_advance_nothing){
    FakeSink sink;JournalWriter writer(sink,{identity(),3,header()});
    auto wrong=batch({1});wrong.writer.writer_epoch={2};CHECK_EQ(writer.append(wrong).error,JournalAppendError::WrongWriter);
    CHECK(sink.bytes.empty());CHECK(!writer.snapshot().last_written);CHECK_EQ(writer.snapshot().next_batch.value,1U);
    FakeSink sink2;JournalWriter second(sink2,{identity(),3,header()});
    CHECK_EQ(second.append(batch({1},2,0)).error,JournalAppendError::SequenceMismatch);
    CHECK(sink2.bytes.empty());CHECK(!second.snapshot().last_written);CHECK_EQ(second.snapshot().next_batch.value,1U);
}
TEST_CASE(JOURNAL_WRITER_sink_failure_preserves_last_written_and_next_batch){
    FakeSink sink;sink.fail_after=journal_batch_header_size+5;JournalWriter writer(sink,{identity(),3,header()});
    CHECK_EQ(writer.append(batch({1})).error,JournalAppendError::WriteFailed);
    const auto snapshot=writer.snapshot();CHECK_EQ(snapshot.written_sequence,0U);CHECK(!snapshot.last_written);
    CHECK_EQ(snapshot.next_batch.value,1U);CHECK_EQ(snapshot.fault->batch,1U);CHECK_EQ(snapshot.fault->sequence,1U);
    CHECK_EQ(snapshot.fault->offset,journal_batch_header_size+5);CHECK(!sink.bytes.empty());
}
TEST_CASE(JOURNAL_WRITER_sequence_exhaustion_fail_closed_without_wrap){
    const auto maximum=std::numeric_limits<std::uint64_t>::max();
    FakeSink sink2;JournalWriter seq_writer(sink2,{identity(),3,header()});
    JournalWriterTestPeer::prime(seq_writer,{1},{maximum-1});
    JournalBatch last_sequence;last_sequence.writer=identity();last_sequence.batch={1};last_sequence.previous_last={maximum-1};
    last_sequence.records.push_back({JournalRecordType::TxInput,1,{maximum},{std::byte{1}}});
    CHECK_EQ(seq_writer.append(last_sequence).error,JournalAppendError::None);
    CHECK_EQ(seq_writer.snapshot().state,JournalWriterState::Exhausted);
    CHECK_EQ(seq_writer.append(last_sequence).error,JournalAppendError::CounterExhausted);
    FakeSink sink3;JournalWriter batch_writer(sink3,{identity(),3,header()});
    JournalWriterTestPeer::prime(batch_writer,{maximum},{0});
    JournalBatch last_batch;last_batch.writer=identity();last_batch.batch={maximum};last_batch.previous_last={0};
    last_batch.records.push_back({JournalRecordType::TxInput,1,{1},{std::byte{1}}});
    CHECK_EQ(batch_writer.append(last_batch).error,JournalAppendError::None);
    CHECK_EQ(batch_writer.snapshot().state,JournalWriterState::Exhausted);CHECK_EQ(batch_writer.snapshot().next_batch.value,0U);
    CHECK_EQ(batch_writer.append(last_batch).error,JournalAppendError::CounterExhausted);
}
TEST_CASE(JOURNAL_WRITER_exhausted_written_prefix_can_be_synced){
    const auto maximum=std::numeric_limits<std::uint64_t>::max();
    SyncSink sink;JournalWriter writer(sink,{identity(),3,header()});
    const JournalBatchBoundary last{identity(),{1},{maximum-1},{maximum-1},{maximum-2}};
    JournalWriterTestPeer::prime(writer,{1},{maximum-1},last);
    JournalBatch final_batch;final_batch.writer=identity();final_batch.batch={1};final_batch.previous_last={maximum-1};
    final_batch.records.push_back({JournalRecordType::TxInput,1,{maximum},{std::byte{1}}});
    CHECK_EQ(writer.append(final_batch).error,JournalAppendError::None);
    CHECK_EQ(writer.snapshot().state,JournalWriterState::Exhausted);
    const auto result=writer.sync_durable();
    CHECK_EQ(result.error,JournalSyncError::None);
    CHECK(result.synced);
    CHECK_EQ(result.durable_sequence,maximum);
    const JournalDurabilityAcknowledgement acknowledgement{identity(),{1},{maximum}};
    const auto accepted=writer.acknowledge(acknowledgement);
    CHECK_EQ(accepted.status,JournalAckStatus::Accepted);
    CHECK_EQ(accepted.acknowledged_sequence,maximum);
    CHECK_EQ(writer.snapshot().state,JournalWriterState::Exhausted);
    CHECK_EQ(writer.append(final_batch).error,JournalAppendError::CounterExhausted);
    CHECK_EQ(sink.syncs,1U);
}
TEST_CASE(JOURNAL_WRITER_limits_and_invalid_configuration_are_rejected){
    FakeSink sink;JournalWriterConfig config{identity(),3,{{"fixture.journal"},{1},3,journal_max_batch_bytes}};
    JournalWriter writer(sink,config);CHECK_EQ(writer.append(batch({1})).error,JournalAppendError::InvalidBatch);
    CHECK(sink.bytes.empty());CHECK_EQ(writer.snapshot().state,JournalWriterState::Poisoned);
    CHECK_THROWS(JournalWriter(sink,{{},{3}}),std::invalid_argument);
    CHECK_THROWS(JournalWriter(sink,{identity(),0,header()}),std::invalid_argument);
    CHECK_THROWS(JournalWriter(sink,{identity(),1001,header()}),std::invalid_argument);
    CHECK_THROWS(JournalWriter(sink,{identity(),3,{{"fixture.journal"},{1},0,journal_max_batch_bytes}}),std::invalid_argument);
}
TEST_CASE(JOURNAL_WRITER_writer_epoch_must_match_header_created_epoch){
    FakeSink sink;
    JournalWriterConfig config{identity(),3,header()};
    config.writer.writer_epoch={2};
    CHECK_THROWS(JournalWriter(sink,config),std::invalid_argument);
}
TEST_CASE(JOURNAL_WRITER_ordinary_construction_has_fixed_prefix_and_no_public_priming){
    FakeSink sink;JournalWriter writer(sink,{identity(),3,header()});
    const auto snapshot=writer.snapshot();CHECK_EQ(snapshot.next_batch.value,1U);CHECK_EQ(snapshot.written_sequence,0U);CHECK_EQ(snapshot.produced_sequence,0U);
    CHECK_EQ(writer.append(batch({6},1,5)).error,JournalAppendError::SequenceMismatch);CHECK(sink.bytes.empty());
    CHECK_EQ(writer.snapshot().state,JournalWriterState::Poisoned);
}
