#include "p03/journal_writer.hpp"
#include <limits>
#include <new>
#include <stdexcept>
#include <utility>

namespace p03 {
JournalWriter::JournalWriter(JournalSink& sink,JournalWriterConfig config)
    :sink_(sink),config_(std::move(config)){
    const auto limits=journal_limits(config_.header);
    if(!config_.writer.valid() || config_.max_zero_progress_retries==0 || config_.max_zero_progress_retries>1000 ||
       config_.writer.journal!=config_.header.journal || config_.header.created_writer_epoch.value==0 ||
       limits.max_record_payload==0 || limits.max_record_payload>journal_max_record_payload ||
       limits.max_batch_bytes==0 || limits.max_batch_bytes>journal_max_batch_bytes ||
       limits.max_records_per_batch==0 || limits.max_records_per_batch>journal_max_records_per_batch)
        throw std::invalid_argument("valid Journal writer identity, header limits and bounded retry budget required");
}
JournalAppendResult JournalWriter::fail(JournalAppendError error,JournalFormatError format,std::uint64_t batch,
    std::uint64_t sequence,std::size_t offset,bool io,std::int32_t io_error){
    state_=JournalWriterState::Poisoned;
    fault_=JournalWriterFault{error,format,io,io_error,batch,sequence,offset};
    return {error,format,false,{},produced_sequence_,written_sequence_};
}
JournalAppendResult JournalWriter::append(JournalBatch batch){
    if(state_==JournalWriterState::Exhausted)
        return {JournalAppendError::CounterExhausted,JournalFormatError::None,false,{},produced_sequence_,written_sequence_};
    if(state_!=JournalWriterState::Healthy)
        return {JournalAppendError::Poisoned,JournalFormatError::None,false,{},produced_sequence_,written_sequence_};
    const auto validation=validate_journal_batch(batch,config_.header);
    if(validation!=JournalFormatError::None)return fail(JournalAppendError::InvalidBatch,validation,batch.batch.value,0,0);
    if(batch.writer!=config_.writer)return fail(JournalAppendError::WrongWriter,JournalFormatError::WrongIdentity,batch.batch.value,0,0);
    if(next_batch_.value==0 || batch.batch!=next_batch_ || batch.previous_last.value!=written_sequence_)
        return fail(JournalAppendError::SequenceMismatch,JournalFormatError::InvalidSequence,batch.batch.value,0,0);
    JournalBatchEncodeResult encoded;
    try{
        encoded=encode_journal_batch(batch,config_.header);
    }catch(const std::bad_alloc&){
        return fail(JournalAppendError::AllocationFailure,JournalFormatError::None,batch.batch.value,0,0);
    }catch(...){
        return fail(JournalAppendError::InternalFailure,JournalFormatError::None,batch.batch.value,0,0);
    }
    if(encoded.error!=JournalFormatError::None)
        return fail(JournalAppendError::InvalidBatch,encoded.error,batch.batch.value,0,0);
    produced_sequence_=encoded.boundary.last.value;
    std::size_t offset=0;std::size_t zero_progress=0;
    while(offset<encoded.bytes.size()){
        const auto remaining=encoded.bytes.size()-offset;
        JournalWriteResult result;
        try{
            result=sink_.write(std::span<const std::byte>(encoded.bytes).subspan(offset));
        }catch(...){
            return fail(JournalAppendError::SinkException,JournalFormatError::None,
                batch.batch.value,encoded.boundary.last.value,offset,true,0);
        }
        if(result.failed)return fail(JournalAppendError::WriteFailed,JournalFormatError::None,
            batch.batch.value,encoded.boundary.last.value,offset,true,result.error);
        if(result.written==0){
            if(++zero_progress>config_.max_zero_progress_retries)
                return fail(JournalAppendError::NoProgress,JournalFormatError::None,batch.batch.value,encoded.boundary.last.value,offset);
            continue;
        }
        zero_progress=0;
        if(result.written>remaining)
            return fail(JournalAppendError::SinkContract,JournalFormatError::InvalidLength,batch.batch.value,encoded.boundary.last.value,offset);
        offset+=result.written;
    }
    written_sequence_=encoded.boundary.last.value;
    last_written_=encoded.boundary;
    if(next_batch_.value==std::numeric_limits<std::uint64_t>::max() ||
       encoded.boundary.last.value==std::numeric_limits<std::uint64_t>::max()){
        state_=JournalWriterState::Exhausted;
        next_batch_.value=0;
    }else ++next_batch_.value;
    return {JournalAppendError::None,JournalFormatError::None,true,encoded.boundary,produced_sequence_,written_sequence_};
}
JournalWriterSnapshot JournalWriter::snapshot() const {
    return {state_,produced_sequence_,written_sequence_,next_batch_,last_written_,fault_};
}
} // namespace p03
