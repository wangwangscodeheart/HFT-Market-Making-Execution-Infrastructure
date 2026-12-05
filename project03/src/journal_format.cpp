#include "p03/journal_format.hpp"
#include <algorithm>
#include <array>
#include <limits>
#include <string>

namespace p03 {
namespace {
constexpr std::array<std::uint8_t,8> file_magic{'P','0','3','J','N','L','1','\0'};
constexpr std::array<std::uint8_t,8> batch_magic{'P','0','3','B','A','T','1','\0'};
constexpr std::array<std::uint8_t,8> trailer_magic{'P','0','3','E','N','D','1','\0'};
constexpr std::array<std::uint8_t,4> record_magic{'R','E','C','1'};

std::uint8_t to_u8(std::byte value){return std::to_integer<std::uint8_t>(value);}
std::byte to_byte(std::uint8_t value){return static_cast<std::byte>(value);}
void put_u16(std::span<std::byte> out,std::size_t offset,std::uint16_t value){
    out[offset]=to_byte(static_cast<std::uint8_t>(value&0xffU));
    out[offset+1]=to_byte(static_cast<std::uint8_t>((value>>8U)&0xffU));
}
void put_u32(std::span<std::byte> out,std::size_t offset,std::uint32_t value){
    for(std::size_t i=0;i<4;++i)out[offset+i]=to_byte(static_cast<std::uint8_t>((value>>(8U*i))&0xffU));
}
void put_u64(std::span<std::byte> out,std::size_t offset,std::uint64_t value){
    for(std::size_t i=0;i<8;++i)out[offset+i]=to_byte(static_cast<std::uint8_t>((value>>(8U*i))&0xffU));
}
std::uint16_t get_u16(std::span<const std::byte> in,std::size_t offset){
    return static_cast<std::uint16_t>(to_u8(in[offset]) | static_cast<std::uint16_t>(to_u8(in[offset+1])<<8U));
}
std::uint32_t get_u32(std::span<const std::byte> in,std::size_t offset){
    std::uint32_t value{};
    for(std::size_t i=0;i<4;++i)value|=static_cast<std::uint32_t>(to_u8(in[offset+i]))<<(8U*i);
    return value;
}
std::uint64_t get_u64(std::span<const std::byte> in,std::size_t offset){
    std::uint64_t value{};
    for(std::size_t i=0;i<8;++i)value|=static_cast<std::uint64_t>(to_u8(in[offset+i]))<<(8U*i);
    return value;
}
void put_magic(std::span<std::byte> out,std::size_t offset,std::span<const std::uint8_t> magic){
    for(std::size_t i=0;i<magic.size();++i)out[offset+i]=to_byte(magic[i]);
}
bool has_magic(std::span<const std::byte> in,std::size_t offset,std::span<const std::uint8_t> magic){
    if(in.size()<offset+magic.size())return false;
    for(std::size_t i=0;i<magic.size();++i)if(to_u8(in[offset+i])!=magic[i])return false;
    return true;
}
bool zero_bytes(std::span<const std::byte> bytes,std::size_t begin,std::size_t count){
    for(std::size_t i=0;i<count;++i)if(to_u8(bytes[begin+i])!=0)return false;
    return true;
}
std::uint32_t crc_with_zeroed_field(std::span<const std::byte> bytes,std::size_t field,std::size_t size){
    std::vector<std::byte> copy(bytes.begin(),bytes.end());
    for(std::size_t i=0;i<size;++i)copy[field+i]=std::byte{0};
    return journal_crc32(copy);
}
bool record_type_valid(JournalRecordType type){
    return type>=JournalRecordType::TxInput && type<=JournalRecordType::RecoveryMarker;
}
bool limits_valid(const JournalLimits& limits){
    return limits.max_record_payload!=0 && limits.max_record_payload<=journal_max_record_payload &&
        limits.max_batch_bytes!=0 && limits.max_batch_bytes<=journal_max_batch_bytes &&
        limits.max_records_per_batch!=0 && limits.max_records_per_batch<=journal_max_records_per_batch;
}
JournalFormatError boundary_error(const JournalBatch& batch,JournalSequence first,JournalSequence last){
    const JournalBatchBoundary boundary{batch.writer,batch.batch,first,last,batch.previous_last};
    const auto error=boundary.validate_shape();
    if(error==Error::None)return JournalFormatError::None;
    if(error==Error::IdExhausted)return JournalFormatError::IntegerOverflow;
    return JournalFormatError::InvalidSequence;
}
}

std::uint32_t journal_crc32(std::span<const std::byte> bytes) noexcept {
    std::uint32_t crc=0xffffffffU;
    for(const auto value:bytes){
        crc^=to_u8(value);
        for(int bit=0;bit<8;++bit){
            const auto mask=0U-static_cast<std::uint32_t>(crc&1U);
            crc=(crc>>1U)^(0xedb88320U&mask);
        }
    }
    return ~crc;
}

JournalFormatError validate_journal_batch(const JournalBatch& batch,const JournalFileHeader& header) noexcept {
    const auto limits=journal_limits(header);
    if(!limits_valid(limits))return JournalFormatError::InvalidLength;
    if(!batch.writer.valid() || batch.writer.journal!=header.journal)return JournalFormatError::WrongIdentity;
    if(batch.batch.value==0 || batch.previous_last.value==std::numeric_limits<std::uint64_t>::max())
        return JournalFormatError::InvalidSequence;
    if(batch.records.empty())return JournalFormatError::EmptyBatch;
    if(batch.records.size()>limits.max_records_per_batch)return JournalFormatError::TooManyRecords;
    const auto first=batch.previous_last.value+1;
    if(batch.records.size()-1>std::numeric_limits<std::uint64_t>::max()-first)return JournalFormatError::IntegerOverflow;
    const auto last=first+static_cast<std::uint64_t>(batch.records.size()-1);
    std::size_t records_bytes{};
    for(std::size_t i=0;i<batch.records.size();++i){
        const auto& record=batch.records[i];
        if(!record_type_valid(record.type))return JournalFormatError::InvalidRecordType;
        if(record.schema_version==0)return JournalFormatError::InvalidLength;
        if(record.sequence.value!=first+i)return JournalFormatError::InvalidSequence;
        if(record.payload.size()>limits.max_record_payload)return JournalFormatError::PayloadTooLarge;
        const auto record_bytes=journal_record_header_size+record.payload.size();
        if(record_bytes>limits.max_batch_bytes-records_bytes)return JournalFormatError::BatchTooLarge;
        records_bytes+=record_bytes;
    }
    return boundary_error(batch,{first},{last});
}

std::optional<JournalBatchBoundary> journal_batch_boundary(const JournalBatch& batch,const JournalFileHeader& header) noexcept {
    if(validate_journal_batch(batch,header)!=JournalFormatError::None)return {};
    const auto first=batch.previous_last.value+1;
    const auto last=first+static_cast<std::uint64_t>(batch.records.size()-1);
    return JournalBatchBoundary{batch.writer,batch.batch,{first},{last},batch.previous_last};
}

JournalFormatError validate_journal_file_header(const JournalFileHeader& header) noexcept {
    if(!header.journal.valid() || header.created_writer_epoch.value==0 ||
       header.max_record_payload==0 || header.max_record_payload>journal_max_record_payload ||
       header.max_batch_bytes==0 || header.max_batch_bytes>journal_max_batch_bytes)
        return JournalFormatError::InvalidLength;
    return JournalFormatError::None;
}

std::vector<std::byte> encode_journal_file_header(const JournalFileHeader& header){
    if(validate_journal_file_header(header)!=JournalFormatError::None)return {};
    std::vector<std::byte> out(journal_file_header_size,std::byte{0});
    const auto view=std::span<std::byte>(out);
    put_magic(view,0,file_magic);put_u32(view,8,journal_wire_version);
    put_u32(view,12,static_cast<std::uint32_t>(journal_file_header_size));
    put_u32(view,16,static_cast<std::uint32_t>(header.journal.value.size()));put_u32(view,20,0);
    put_u64(view,24,header.created_writer_epoch.value);put_u32(view,32,header.max_record_payload);
    put_u32(view,36,header.max_batch_bytes);
    for(std::size_t i=0;i<header.journal.value.size();++i)out[40+i]=to_byte(static_cast<std::uint8_t>(header.journal.value[i]));
    put_u32(view,188,crc_with_zeroed_field(view,188,4));
    return out;
}

JournalFileHeaderResult decode_journal_file_header(std::span<const std::byte> bytes){
    if(bytes.size()<journal_file_header_size)return {JournalFormatError::Truncated,{}};
    const auto view=bytes.first(journal_file_header_size);
    if(!has_magic(view,0,file_magic))return {JournalFormatError::InvalidMagic,{}};
    if(get_u32(view,8)!=journal_wire_version)return {JournalFormatError::UnsupportedVersion,{}};
    if(get_u32(view,12)!=journal_file_header_size)return {JournalFormatError::InvalidLength,{}};
    if(get_u32(view,20)!=0 || !zero_bytes(view,168,20))return {JournalFormatError::UnsupportedFlags,{}};
    if(get_u32(view,188)!=crc_with_zeroed_field(view,188,4))return {JournalFormatError::ChecksumMismatch,{}};
    const auto journal_length=get_u32(view,16);if(journal_length==0 || journal_length>128)return {JournalFormatError::InvalidLength,{}};
    if(!zero_bytes(view,40+journal_length,128-journal_length))return {JournalFormatError::UnsupportedFlags,{}};
    JournalFileHeader header;
    header.journal.value.reserve(journal_length);
    for(std::uint32_t i=0;i<journal_length;++i)header.journal.value.push_back(static_cast<char>(to_u8(view[40+i])));
    header.created_writer_epoch={get_u64(view,24)};header.max_record_payload=get_u32(view,32);header.max_batch_bytes=get_u32(view,36);
    if(!header.journal.valid() || header.created_writer_epoch.value==0 ||
       header.max_record_payload==0 || header.max_record_payload>journal_max_record_payload ||
       header.max_batch_bytes==0 || header.max_batch_bytes>journal_max_batch_bytes)
        return {JournalFormatError::InvalidLength,{}};
    return {JournalFormatError::None,header};
}

JournalLimits journal_limits(const JournalFileHeader& header) noexcept {
    return {header.max_record_payload,header.max_batch_bytes,journal_max_records_per_batch};
}

JournalBatchEncodeResult encode_journal_batch(const JournalBatch& batch,const JournalFileHeader& header){
    const auto validation=validate_journal_batch(batch,header);if(validation!=JournalFormatError::None)return {validation,{}, {}};
    const auto boundary=*journal_batch_boundary(batch,header);
    std::vector<std::byte> records;
    for(const auto& record:batch.records){
        std::array<std::byte,journal_record_header_size> record_header{};
        const auto view=std::span<std::byte>(record_header);
        put_magic(view,0,record_magic);put_u16(view,4,static_cast<std::uint16_t>(record.type));
        put_u16(view,6,record.schema_version);put_u16(view,8,0);put_u16(view,10,0);
        put_u64(view,12,record.sequence.value);put_u32(view,20,static_cast<std::uint32_t>(record.payload.size()));
        put_u32(view,24,journal_crc32(record.payload));put_u32(view,28,crc_with_zeroed_field(view,28,4));
        records.insert(records.end(),record_header.begin(),record_header.end());
        records.insert(records.end(),record.payload.begin(),record.payload.end());
    }
    if(records.size()>std::numeric_limits<std::uint32_t>::max())return {JournalFormatError::BatchTooLarge,{}, {}};
    std::vector<std::byte> output;
    output.reserve(journal_batch_header_size+records.size()+journal_batch_trailer_size);
    std::array<std::byte,journal_batch_header_size> batch_header{};
    const auto header_view=std::span<std::byte>(batch_header);
    put_magic(header_view,0,batch_magic);put_u32(header_view,8,journal_wire_version);
    put_u32(header_view,12,static_cast<std::uint32_t>(journal_batch_header_size));put_u32(header_view,16,0);
    put_u32(header_view,20,static_cast<std::uint32_t>(batch.records.size()));
    put_u64(header_view,24,batch.writer.writer_epoch.value);put_u64(header_view,32,batch.batch.value);
    put_u64(header_view,40,boundary.first.value);put_u64(header_view,48,boundary.last.value);
    put_u64(header_view,56,batch.previous_last.value);put_u32(header_view,64,static_cast<std::uint32_t>(records.size()));
    put_u32(header_view,68,static_cast<std::uint32_t>(batch.writer.journal.value.size()));
    for(std::size_t i=0;i<batch.writer.journal.value.size();++i)batch_header[72+i]=to_byte(static_cast<std::uint8_t>(batch.writer.journal.value[i]));
    put_u32(header_view,journal_batch_header_size-8,crc_with_zeroed_field(header_view,journal_batch_header_size-8,4));
    output.insert(output.end(),batch_header.begin(),batch_header.end());
    output.insert(output.end(),records.begin(),records.end());
    std::array<std::byte,journal_batch_trailer_size> trailer{};
    const auto trailer_view=std::span<std::byte>(trailer);
    put_magic(trailer_view,0,trailer_magic);put_u32(trailer_view,8,journal_wire_version);
    put_u32(trailer_view,12,static_cast<std::uint32_t>(journal_batch_trailer_size));
    put_u64(trailer_view,16,batch.writer.writer_epoch.value);put_u64(trailer_view,24,batch.batch.value);
    put_u64(trailer_view,32,boundary.last.value);put_u32(trailer_view,40,static_cast<std::uint32_t>(batch.records.size()));
    put_u32(trailer_view,44,static_cast<std::uint32_t>(records.size()));put_u32(trailer_view,48,journal_crc32(records));
    put_u32(trailer_view,52,crc_with_zeroed_field(trailer_view,52,4));
    output.insert(output.end(),trailer.begin(),trailer.end());
    return {JournalFormatError::None,std::move(output),boundary};
}

JournalBatchDecodeResult decode_journal_batch(std::span<const std::byte> bytes,const JournalFileHeader& header_identity){
    if(bytes.size()<16)return {JournalFormatError::Truncated,{},{},0};
    if(!has_magic(bytes,0,batch_magic))return {JournalFormatError::InvalidMagic,{},{},0};
    if(get_u32(bytes,8)!=journal_wire_version)return {JournalFormatError::UnsupportedVersion,{},{},0};
    if(get_u32(bytes,12)!=journal_batch_header_size)return {JournalFormatError::InvalidLength,{},{},0};
    if(bytes.size()<journal_batch_header_size)return {JournalFormatError::Truncated,{},{},0};
    const auto limits=journal_limits(header_identity);
    if(!limits_valid(limits))return {JournalFormatError::InvalidLength,{},{},0};
    const auto header=bytes.first(journal_batch_header_size);
    if(get_u32(header,16)!=0 || !zero_bytes(header,journal_batch_header_size-4,4))return {JournalFormatError::UnsupportedFlags,{},{},0};
    if(get_u32(header,journal_batch_header_size-8)!=crc_with_zeroed_field(header,journal_batch_header_size-8,4))return {JournalFormatError::ChecksumMismatch,{},{},0};
    const auto journal_length=get_u32(header,68);if(journal_length==0 || journal_length>128)return {JournalFormatError::InvalidLength,{},{},0};
    if(!zero_bytes(header,72+journal_length,128-journal_length))return {JournalFormatError::UnsupportedFlags,{},{},0};
    JournalId batch_journal;batch_journal.value.reserve(journal_length);
    for(std::uint32_t i=0;i<journal_length;++i)batch_journal.value.push_back(static_cast<char>(to_u8(header[72+i])));
    if(batch_journal!=header_identity.journal)return {JournalFormatError::WrongIdentity,{},{},0};
    const auto record_count=get_u32(header,20);const auto records_bytes=get_u32(header,64);
    if(record_count==0)return {JournalFormatError::EmptyBatch,{},{},0};
    if(record_count>limits.max_records_per_batch)return {JournalFormatError::TooManyRecords,{},{},0};
    if(records_bytes>limits.max_batch_bytes)return {JournalFormatError::BatchTooLarge,{},{},0};
    const auto total=journal_batch_header_size+static_cast<std::size_t>(records_bytes)+journal_batch_trailer_size;
    if(bytes.size()<total)return {JournalFormatError::Truncated,{},{},0};
    JournalBatch batch;batch.writer={batch_journal,{get_u64(header,24)}};
    batch.batch={get_u64(header,32)};batch.previous_last={get_u64(header,56)};
    std::size_t offset=journal_batch_header_size;
    batch.records.reserve(record_count);
    for(std::uint32_t i=0;i<record_count;++i){
        if(offset+journal_record_header_size>journal_batch_header_size+records_bytes)return {JournalFormatError::Truncated,{},{},0};
        const auto record_header=bytes.subspan(offset,journal_record_header_size);
        if(!has_magic(record_header,0,record_magic))return {JournalFormatError::InvalidMagic,{},{},0};
        if(get_u16(record_header,8)!=0 || get_u16(record_header,10)!=0)return {JournalFormatError::UnsupportedFlags,{},{},0};
        if(get_u32(record_header,28)!=crc_with_zeroed_field(record_header,28,4))return {JournalFormatError::ChecksumMismatch,{},{},0};
        const auto type=static_cast<JournalRecordType>(get_u16(record_header,4));
        if(!record_type_valid(type))return {JournalFormatError::InvalidRecordType,{},{},0};
        const auto schema=get_u16(record_header,6);if(schema==0)return {JournalFormatError::InvalidLength,{},{},0};
        const auto payload_length=get_u32(record_header,20);
        if(payload_length>limits.max_record_payload)return {JournalFormatError::PayloadTooLarge,{},{},0};
        if(offset+journal_record_header_size+payload_length>journal_batch_header_size+records_bytes)return {JournalFormatError::Truncated,{},{},0};
        const auto payload=bytes.subspan(offset+journal_record_header_size,payload_length);
        if(get_u32(record_header,24)!=journal_crc32(payload))return {JournalFormatError::ChecksumMismatch,{},{},0};
        batch.records.push_back({type,schema,{get_u64(record_header,12)},std::vector<std::byte>(payload.begin(),payload.end())});
        offset+=journal_record_header_size+payload_length;
    }
    if(offset!=journal_batch_header_size+records_bytes)return {JournalFormatError::InvalidLength,{},{},0};
    const auto trailer=bytes.subspan(offset,journal_batch_trailer_size);
    if(!has_magic(trailer,0,trailer_magic))return {JournalFormatError::InvalidMagic,{},{},0};
    if(get_u32(trailer,8)!=journal_wire_version)return {JournalFormatError::UnsupportedVersion,{},{},0};
    if(get_u32(trailer,12)!=journal_batch_trailer_size)return {JournalFormatError::InvalidLength,{},{},0};
    if(get_u32(trailer,52)!=crc_with_zeroed_field(trailer,52,4))return {JournalFormatError::ChecksumMismatch,{},{},0};
    if(!zero_bytes(trailer,56,8))return {JournalFormatError::UnsupportedFlags,{},{},0};
    if(get_u64(trailer,16)!=get_u64(header,24) || get_u64(trailer,24)!=get_u64(header,32) ||
       get_u64(trailer,32)!=get_u64(header,48) || get_u32(trailer,40)!=record_count ||
       get_u32(trailer,44)!=records_bytes ||
       get_u32(trailer,48)!=journal_crc32(bytes.subspan(journal_batch_header_size,records_bytes)))
        return {JournalFormatError::ChecksumMismatch,{},{},0};
    const auto validation=validate_journal_batch(batch,header_identity);if(validation!=JournalFormatError::None)return {validation,{},{},0};
    const auto boundary=*journal_batch_boundary(batch,header_identity);
    if(boundary.first.value!=get_u64(header,40) || boundary.last.value!=get_u64(header,48))
        return {JournalFormatError::InvalidSequence,{},{},0};
    return {JournalFormatError::None,std::move(batch),boundary,total};
}
} // namespace p03
