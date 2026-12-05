#include "p03/journal_admission.hpp"
#include <algorithm>
#include <limits>
#include <new>
#include <stdexcept>

namespace p03 {
namespace {
using Size=std::size_t;
constexpr auto max_size=std::numeric_limits<Size>::max();

std::optional<Size> wire_size(const JournalBatch& batch){
    Size total=journal_batch_header_size;
    for(const auto& record:batch.records){
        if(record.payload.size()>max_size-journal_record_header_size)return {};
        const auto add=journal_record_header_size+record.payload.size();
        if(total>max_size-add)return {};
        total+=add;
    }
    if(total>max_size-journal_batch_trailer_size)return {};
    return total+journal_batch_trailer_size;
}
std::optional<Size> memory_size(const JournalBatch& batch){
    Size total=sizeof(JournalBatch);
    if(batch.records.capacity()>max_size/sizeof(JournalRecord))return {};
    const auto records_bytes=batch.records.capacity()*sizeof(JournalRecord);
    if(total>max_size-records_bytes)return {};
    total+=records_bytes;
    for(const auto& record:batch.records){
        if(total>max_size-record.payload.capacity())return {};
        total+=record.payload.capacity();
    }
    return total;
}
JournalAdmissionResult reject(JournalAdmissionError error,JournalFormatError format,bool retryable,
    JournalQueuedBatch&& rejected,std::uint64_t produced) {
    return {error,format,false,false,retryable,JournalBatchBoundary{},produced,
        std::optional<JournalQueuedBatch>{std::move(rejected)}};
}
}
JournalAdmissionQueue::JournalAdmissionQueue(JournalAdmissionConfig config)
    :config_(std::move(config)),queue_(config_.queue_capacity){
    if(!config_.writer.valid() || validate_journal_file_header(config_.header)!=JournalFormatError::None ||
       config_.writer.journal!=config_.header.journal ||
       config_.writer.writer_epoch!=config_.header.created_writer_epoch ||
       config_.queue_capacity==0 || config_.queue_capacity>65536 ||
       config_.max_queued_wire_bytes==0 || config_.max_queued_memory_bytes==0)
        throw std::invalid_argument("valid Journal admission config required");
    max_pending_batches_=config_.queue_capacity+1;
    in_flight_.reserve(max_pending_batches_);
}
void JournalAdmissionQueue::poison_locked() noexcept {
    poisoned_=true;
    accepting_=false;
    closed_=true;
    queue_.close();
}
JournalAdmissionResult JournalAdmissionQueue::admit(JournalBatch batch){
    std::unique_lock lock(mutex_);
    if(poisoned_){
        ++invalid_rejected_count_;
        return reject(JournalAdmissionError::Poisoned,JournalFormatError::None,false,
            JournalQueuedBatch{std::move(batch),0,0},produced_sequence_);
    }
    if(counter_exhausted_){
        ++stopped_rejected_count_;
        return reject(JournalAdmissionError::CounterExhausted,JournalFormatError::None,false,
            JournalQueuedBatch{std::move(batch),0,0},produced_sequence_);
    }
    if(closed_){
        ++stopped_rejected_count_;
        return reject(JournalAdmissionError::Stopped,JournalFormatError::None,false,
            JournalQueuedBatch{std::move(batch),0,0},produced_sequence_);
    }
    if(batch.writer!=config_.writer){
        poison_locked();
        ++invalid_rejected_count_;
        return reject(JournalAdmissionError::WrongWriter,JournalFormatError::WrongIdentity,false,
            JournalQueuedBatch{std::move(batch),0,0},produced_sequence_);
    }
    const auto format=validate_journal_batch(batch,config_.header);
    if(format!=JournalFormatError::None){
        poison_locked();
        ++invalid_rejected_count_;
        return reject(JournalAdmissionError::InvalidBatch,format,false,
            JournalQueuedBatch{std::move(batch),0,0},produced_sequence_);
    }
    const auto boundary=journal_batch_boundary(batch,config_.header);
    if(!boundary){
        poison_locked();
        ++invalid_rejected_count_;
        return reject(JournalAdmissionError::InvalidBatch,JournalFormatError::InvalidLength,false,
            JournalQueuedBatch{std::move(batch),0,0},produced_sequence_);
    }
    if(boundary->batch!=next_batch_ || boundary->previous_last.value!=produced_sequence_){
        poison_locked();
        ++invalid_rejected_count_;
        return reject(JournalAdmissionError::SequenceMismatch,JournalFormatError::InvalidSequence,false,
            JournalQueuedBatch{std::move(batch),0,0},produced_sequence_);
    }
    const auto wire=wire_size(batch);
    const auto memory=memory_size(batch);
    if(!wire || !memory){
        poison_locked();
        ++invalid_rejected_count_;
        return reject(JournalAdmissionError::InternalFailure,JournalFormatError::IntegerOverflow,false,
            JournalQueuedBatch{std::move(batch),0,0},produced_sequence_);
    }
    if(next_token_==0){
        poison_locked();
        ++invalid_rejected_count_;
        return reject(JournalAdmissionError::InternalFailure,JournalFormatError::None,false,
            JournalQueuedBatch{std::move(batch),*wire,*memory},produced_sequence_);
    }
    JournalQueuedBatch queued{std::move(batch),*wire,*memory,next_token_++};
    const auto used_wire=queued_wire_bytes_+in_flight_wire_bytes_;
    const auto used_memory=queued_memory_bytes_+in_flight_memory_bytes_;
    if(queued_batches_+in_flight_batches_+1>max_pending_batches_){
        ++queue_full_count_;
        return reject(JournalAdmissionError::QueueFull,JournalFormatError::None,true,
            std::move(queued),produced_sequence_);
    }
    if(used_wire>config_.max_queued_wire_bytes || *wire>config_.max_queued_wire_bytes-used_wire){
        ++capacity_rejected_count_;
        return reject(JournalAdmissionError::CapacityExceeded,JournalFormatError::None,true,
            std::move(queued),produced_sequence_);
    }
    if(used_memory>config_.max_queued_memory_bytes || *memory>config_.max_queued_memory_bytes-used_memory){
        ++capacity_rejected_count_;
        return reject(JournalAdmissionError::CapacityExceeded,JournalFormatError::None,true,
            std::move(queued),produced_sequence_);
    }
    const auto previous_produced=produced_sequence_;
    const auto previous_next=next_batch_;
    const bool previous_accepting=accepting_;
    const bool previous_exhausted=counter_exhausted_;
    produced_sequence_=boundary->last.value;
    if(boundary->batch.value==std::numeric_limits<std::uint64_t>::max() ||
       boundary->last.value==std::numeric_limits<std::uint64_t>::max()){
        counter_exhausted_=true;
        accepting_=false;
        next_batch_=JournalBatchNumber{0};
    }else{
        next_batch_=JournalBatchNumber{boundary->batch.value+1};
    }
    ++queued_batches_;
    queued_wire_bytes_+=*wire;
    queued_memory_bytes_+=*memory;
    QueueResult pushed=QueueResult::Closed;
    try{pushed=queue_.try_push(std::move(queued));}catch(const std::bad_alloc&){
        produced_sequence_=previous_produced;next_batch_=previous_next;accepting_=previous_accepting;
        counter_exhausted_=previous_exhausted;--queued_batches_;queued_wire_bytes_-=*wire;queued_memory_bytes_-=*memory;
        poison_locked();
        return reject(JournalAdmissionError::AllocationFailure,JournalFormatError::None,false,
            JournalQueuedBatch{std::move(queued.batch),*wire,*memory},produced_sequence_);
    }catch(...){
        produced_sequence_=previous_produced;next_batch_=previous_next;accepting_=previous_accepting;
        counter_exhausted_=previous_exhausted;--queued_batches_;queued_wire_bytes_-=*wire;queued_memory_bytes_-=*memory;
        poison_locked();
        return reject(JournalAdmissionError::InternalFailure,JournalFormatError::None,false,
            JournalQueuedBatch{std::move(queued.batch),*wire,*memory},produced_sequence_);
    }
    if(pushed!=QueueResult::Success){
        produced_sequence_=previous_produced;next_batch_=previous_next;accepting_=previous_accepting;
        counter_exhausted_=previous_exhausted;--queued_batches_;queued_wire_bytes_-=*wire;queued_memory_bytes_-=*memory;
        if(pushed==QueueResult::Closed){++stopped_rejected_count_;return reject(JournalAdmissionError::Stopped,JournalFormatError::None,false,std::move(queued),produced_sequence_);}
        ++queue_full_count_;
        return reject(JournalAdmissionError::QueueFull,JournalFormatError::None,true,std::move(queued),produced_sequence_);
    }
    last_accepted_=*boundary;
    ++accepted_count_;
    return {JournalAdmissionError::None,JournalFormatError::None,true,true,false,*boundary,produced_sequence_,std::nullopt};
}
QueuePop<JournalQueuedBatch> JournalAdmissionQueue::try_take(){
    std::lock_guard lock(mutex_);
    auto pop=queue_.try_pop();
    if(pop.result==QueueResult::Success && pop.value){
        --queued_batches_;
        queued_wire_bytes_-=pop.value->wire_bytes;
        queued_memory_bytes_-=pop.value->memory_bytes;
        ++in_flight_batches_;
        in_flight_wire_bytes_+=pop.value->wire_bytes;
        in_flight_memory_bytes_+=pop.value->memory_bytes;
        in_flight_.push_back({pop.value->token,pop.value->wire_bytes,pop.value->memory_bytes});
    }
    return pop;
}
bool JournalAdmissionQueue::complete(JournalQueuedBatch&& batch) noexcept {
    std::lock_guard lock(mutex_);
    const auto it=std::find_if(in_flight_.begin(),in_flight_.end(),
        [&](const InFlight& entry){return entry.token==batch.token;});
    if(it==in_flight_.end()){
        poison_locked();
        return false;
    }
    --in_flight_batches_;
    in_flight_wire_bytes_-=it->wire_bytes;
    in_flight_memory_bytes_-=it->memory_bytes;
    *it=in_flight_.back();
    in_flight_.pop_back();
    return true;
}
void JournalAdmissionQueue::close() noexcept {
    std::lock_guard lock(mutex_);
    if(closed_)return;
    closed_=true;
    accepting_=false;
    queue_.close();
}
JournalAdmissionSnapshot JournalAdmissionQueue::snapshot() const {
    std::lock_guard lock(mutex_);
    return {accepting_,closed_,poisoned_,counter_exhausted_,produced_sequence_,next_batch_,last_accepted_,
        queued_batches_,in_flight_batches_,queued_wire_bytes_,queued_memory_bytes_,
        in_flight_wire_bytes_,in_flight_memory_bytes_,max_pending_batches_,
        config_.max_queued_wire_bytes,config_.max_queued_memory_bytes,queue_.snapshot(),
        accepted_count_,queue_full_count_,capacity_rejected_count_,stopped_rejected_count_,invalid_rejected_count_};
}
}
