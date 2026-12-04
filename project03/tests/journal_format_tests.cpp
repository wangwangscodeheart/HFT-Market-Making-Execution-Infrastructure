#include "test.hpp"
#include "p03/journal_format.hpp"
#include <array>
#include <cstddef>
#include <cstdint>
#include <numeric>
#include <string_view>
#include <vector>

using namespace p03;
namespace { void put_u32(std::vector<std::byte>&,std::size_t,std::uint32_t); void fix_crc(std::vector<std::byte>&,std::size_t,std::size_t,std::size_t); }

namespace {
JournalIdentity writer(){return {{"fixture.journal"}, {1}};}
JournalFileHeader header(){return {{"fixture.journal"},{1},journal_max_record_payload,journal_max_batch_bytes};}
JournalFileHeader header_for(std::string_view journal){return {JournalId{std::string(journal)},{1},journal_max_record_payload,journal_max_batch_bytes};}
JournalFileHeader header_limits(std::uint32_t record_bytes,std::uint32_t batch_bytes){return {{"fixture.journal"},{1},record_bytes,batch_bytes};}
std::vector<std::byte> payload(std::uint8_t value,std::size_t count=4){
    std::vector<std::byte> result(count);for(auto& b:result)b=static_cast<std::byte>(value);return result;
}
JournalBatch batch(std::vector<std::uint64_t> sequences,std::uint64_t batch_no=1,std::uint64_t previous=0){
    JournalBatch result;result.writer=writer();result.batch={batch_no};result.previous_last={previous};
    for(const auto sequence:sequences)result.records.push_back({JournalRecordType::TxInput,1,{sequence},payload(static_cast<std::uint8_t>(sequence))});
    return result;
}
}

TEST_CASE(JOURNAL_FORMAT_crc32_known_vector_and_header_roundtrip){
    std::array<std::byte,9> text{};for(std::size_t i=0;i<text.size();++i)text[i]=static_cast<std::byte>("123456789"[i]);
    CHECK_EQ(journal_crc32(text),0xCBF43926U);
    JournalFileHeader header{{"fixture.journal"},{7},journal_max_record_payload,journal_max_batch_bytes};
    const auto encoded=encode_journal_file_header(header);CHECK_EQ(encoded.size(),journal_file_header_size);
    const auto decoded=decode_journal_file_header(encoded);CHECK_EQ(decoded.error,JournalFormatError::None);
    CHECK_EQ(decoded.header.journal.value,"fixture.journal");CHECK_EQ(decoded.header.created_writer_epoch.value,7U);
    CHECK_EQ(decoded.header.max_record_payload,journal_max_record_payload);
}
TEST_CASE(JOURNAL_FORMAT_file_header_rejects_magic_version_crc_and_length){
    JournalFileHeader header{{"fixture.journal"},{1},512,4096};auto encoded=encode_journal_file_header(header);
    auto bad=encoded;bad[0]=std::byte{0};CHECK_EQ(decode_journal_file_header(bad).error,JournalFormatError::InvalidMagic);
    bad=encoded;bad[8]=std::byte{2};CHECK_EQ(decode_journal_file_header(bad).error,JournalFormatError::UnsupportedVersion);
    bad=encoded;bad[journal_file_header_size-1]^=std::byte{1};CHECK_EQ(decode_journal_file_header(bad).error,JournalFormatError::ChecksumMismatch);
    bad=encoded;bad.resize(journal_file_header_size-1);CHECK_EQ(decode_journal_file_header(bad).error,JournalFormatError::Truncated);
    header.journal.value.assign(129,'x');CHECK(encode_journal_file_header(header).empty());
}
TEST_CASE(JOURNAL_FORMAT_batch_roundtrip_preserves_records_and_boundary){
    const auto source=batch({1,2,3});const auto encoded=encode_journal_batch(source,header());CHECK_EQ(encoded.error,JournalFormatError::None);
    CHECK(!encoded.bytes.empty());CHECK_EQ(encoded.boundary.first.value,1U);CHECK_EQ(encoded.boundary.last.value,3U);
    const auto decoded=decode_journal_batch(encoded.bytes,header());CHECK_EQ(decoded.error,JournalFormatError::None);
    CHECK_EQ(decoded.consumed,encoded.bytes.size());CHECK_EQ(decoded.batch.batch.value,1U);
    CHECK_EQ(decoded.batch.records.size(),3U);CHECK_EQ(decoded.batch.records[2].sequence.value,3U);
    CHECK_EQ(decoded.boundary.last.value,3U);
}
TEST_CASE(JOURNAL_FORMAT_batch_validation_rejects_empty_gap_duplicate_and_writer_mismatch){
    auto empty=batch({});CHECK_EQ(validate_journal_batch(empty,header()),JournalFormatError::EmptyBatch);
    auto gap=batch({1,3});CHECK_EQ(validate_journal_batch(gap,header()),JournalFormatError::InvalidSequence);
    auto duplicate=batch({1,1});CHECK_EQ(validate_journal_batch(duplicate,header()),JournalFormatError::InvalidSequence);
    auto wrong=batch({1});wrong.writer.writer_epoch={0};CHECK_EQ(validate_journal_batch(wrong,header()),JournalFormatError::WrongIdentity);
    auto previous=batch({1},2,std::numeric_limits<std::uint64_t>::max());CHECK_EQ(validate_journal_batch(previous,header()),JournalFormatError::InvalidSequence);
}
TEST_CASE(JOURNAL_FORMAT_batch_limits_reject_oversized_payload_count_and_batch){
    auto oversized=batch({1});oversized.records[0].payload.assign(journal_max_record_payload+1,std::byte{1});
    CHECK_EQ(validate_journal_batch(oversized,header()),JournalFormatError::PayloadTooLarge);
    JournalBatch too_many;too_many.writer=writer();too_many.batch={1};too_many.previous_last={0};
    too_many.records.resize(journal_max_records_per_batch+1);
    for(std::size_t i=0;i<too_many.records.size();++i)too_many.records[i]={JournalRecordType::TxInput,1,{static_cast<std::uint64_t>(i+1)}, {}};
    CHECK_EQ(validate_journal_batch(too_many,header()),JournalFormatError::TooManyRecords);
    JournalBatch too_large;too_large.writer=writer();too_large.batch={1};too_large.previous_last={0};
    for(std::uint64_t i=1;i<=17;++i)too_large.records.push_back({JournalRecordType::TxInput,1,{i},std::vector<std::byte>(journal_max_record_payload,std::byte{1})});
    CHECK_EQ(validate_journal_batch(too_large,header()),JournalFormatError::BatchTooLarge);
}
TEST_CASE(JOURNAL_FORMAT_decode_rejects_truncation_crc_and_length_corruption){
    const auto encoded=encode_journal_batch(batch({1}),header()).bytes;
    auto truncated=encoded;truncated.resize(journal_batch_header_size+journal_record_header_size);CHECK_EQ(decode_journal_batch(truncated,header()).error,JournalFormatError::Truncated);
    auto bad_magic=encoded;bad_magic[0]=std::byte{0};CHECK_EQ(decode_journal_batch(bad_magic,header()).error,JournalFormatError::InvalidMagic);
    auto bad_crc=encoded;bad_crc.back()^=std::byte{1};CHECK_EQ(decode_journal_batch(bad_crc,header()).error,JournalFormatError::ChecksumMismatch);
    auto bad_length=encoded;
    put_u32(bad_length,journal_batch_header_size+20,2);
    put_u32(bad_length,journal_batch_header_size+24,journal_crc32(std::span<const std::byte>(bad_length).subspan(journal_batch_header_size+journal_record_header_size,2)));
    fix_crc(bad_length,journal_batch_header_size,journal_record_header_size,journal_batch_header_size+28);
    CHECK_EQ(decode_journal_batch(bad_length,header()).error,JournalFormatError::InvalidLength);
}
TEST_CASE(JOURNAL_FORMAT_decode_consumes_one_batch_and_leaves_trailing_bytes){
    const auto first=encode_journal_batch(batch({1,2}),header()).bytes;const auto second=encode_journal_batch(batch({3},2,2),header()).bytes;
    std::vector<std::byte> combined=first;combined.insert(combined.end(),second.begin(),second.end());
    const auto decoded=decode_journal_batch(combined,header());CHECK_EQ(decoded.error,JournalFormatError::None);
    CHECK_EQ(decoded.consumed,first.size());CHECK_EQ(decoded.boundary.last.value,2U);
}
namespace {
std::vector<std::byte> from_hex(std::string_view text){
    auto nibble=[](char c)->std::uint8_t{if(c>='0'&&c<='9')return static_cast<std::uint8_t>(c-'0');if(c>='a'&&c<='f')return static_cast<std::uint8_t>(c-'a'+10);return 0;};
    std::vector<std::byte> result;result.reserve(text.size()/2);
    for(std::size_t i=0;i+1<text.size();i+=2)result.push_back(static_cast<std::byte>((nibble(text[i])<<4U)|nibble(text[i+1])));
    return result;
}
void put_u16(std::vector<std::byte>& out,std::size_t at,std::uint16_t value){for(std::size_t i=0;i<2;++i)out[at+i]=static_cast<std::byte>((value>>(8U*i))&0xffU);}
void put_u32(std::vector<std::byte>& out,std::size_t at,std::uint32_t value){for(std::size_t i=0;i<4;++i)out[at+i]=static_cast<std::byte>((value>>(8U*i))&0xffU);}
void put_u64(std::vector<std::byte>& out,std::size_t at,std::uint64_t value){for(std::size_t i=0;i<8;++i)out[at+i]=static_cast<std::byte>((value>>(8U*i))&0xffU);}
std::uint32_t get_u32(const std::vector<std::byte>& in,std::size_t at){std::uint32_t value{};for(std::size_t i=0;i<4;++i)value|=static_cast<std::uint32_t>(std::to_integer<std::uint8_t>(in[at+i]))<<(8U*i);return value;}
void fix_crc(std::vector<std::byte>&,std::size_t,std::size_t,std::size_t);
void repair_record_crcs(std::vector<std::byte>& bytes){const auto records_bytes=get_u32(bytes,64);const auto trailer=journal_batch_header_size+records_bytes;put_u32(bytes,trailer+48,journal_crc32(std::span<const std::byte>(bytes).subspan(journal_batch_header_size,records_bytes)));fix_crc(bytes,trailer,64,trailer+52);}
void put_text(std::vector<std::byte>& out,std::size_t at,std::string_view text){for(std::size_t i=0;i<text.size();++i)out[at+i]=static_cast<std::byte>(text[i]);}
void fix_crc(std::vector<std::byte>& out,std::size_t begin,std::size_t size,std::size_t crc_at){
    put_u32(out,crc_at,0);const auto crc=journal_crc32(std::span<const std::byte>(out).subspan(begin,size));put_u32(out,crc_at,crc);
}
std::vector<std::byte> empty_batch_bytes(){
    std::vector<std::byte> out(journal_batch_header_size+journal_batch_trailer_size,std::byte{0});
    put_text(out,0,"P03BAT1");put_u32(out,8,journal_wire_version);put_u32(out,12,journal_batch_header_size);put_u32(out,16,0);put_u32(out,20,0);
    put_u64(out,24,1);put_u64(out,32,1);put_u64(out,40,0);put_u64(out,48,0);put_u64(out,56,0);put_u32(out,64,0);put_u32(out,68,1);put_text(out,72,"g");
    fix_crc(out,0,journal_batch_header_size,journal_batch_header_size-8);
    const auto trailer=journal_batch_header_size;put_text(out,trailer,"P03END1");put_u32(out,trailer+8,journal_wire_version);
    put_u32(out,trailer+12,64);put_u64(out,trailer+16,1);put_u64(out,trailer+24,1);put_u64(out,trailer+32,0);
    put_u32(out,trailer+40,0);put_u32(out,trailer+44,0);put_u32(out,trailer+48,0);fix_crc(out,trailer,64,trailer+52);
    return out;
}
}

TEST_CASE(JOURNAL_FORMAT_golden_file_header_and_batch_layout){
    const auto expected_header=from_hex(
        "5030334a4e4c310001000000c000000001000000000000000100000000000000000010000000000167000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000e334d808");
    const auto encoded_header=encode_journal_file_header({{"g"},{1},journal_max_record_payload,journal_max_batch_bytes});
    CHECK(encoded_header==expected_header);
    const auto expected_batch=from_hex(
        "503033424154310001000000d0000000000000000100000001000000000000000100000000000000010000000000000001000000000000000000000000000000220000000100000067000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000001e3e7eb000000000524543310100010000000000010000000000000002000000074c6930ca6b9c744142503033454e44310001000000400000000100000000000000010000000000000001000000000000000100000022000000915ae321c0ef8b130000000000000000");
    JournalBatch source;source.writer={{"g"},{1}};source.batch={1};source.previous_last={0};
    source.records.push_back({JournalRecordType::TxInput,1,{1},{std::byte{0x41},std::byte{0x42}}});
    const auto encoded_batch=encode_journal_batch(source,header_for("g"));CHECK(encoded_batch.bytes==expected_batch);
    const auto decoded=decode_journal_batch(expected_batch,header_for("g"));CHECK_EQ(decoded.error,JournalFormatError::None);
    CHECK_EQ(decoded.batch.records.size(),1U);CHECK_EQ(decoded.batch.records[0].payload,source.records[0].payload);
}
TEST_CASE(JOURNAL_FORMAT_decode_empty_batch_is_classified_as_empty){
    const auto bytes=empty_batch_bytes();const auto decoded=decode_journal_batch(bytes,header_for("g"));
    CHECK_EQ(decoded.error,JournalFormatError::EmptyBatch);
}
TEST_CASE(JOURNAL_FORMAT_wrong_journal_and_flags_are_rejected){
    const auto encoded=encode_journal_batch(batch({1}),header()).bytes;
    CHECK_EQ(decode_journal_batch(encoded,header_for("other")).error,JournalFormatError::WrongIdentity);
    auto bad=encoded;put_u32(bad,16,1);fix_crc(bad,0,journal_batch_header_size,journal_batch_header_size-8);CHECK_EQ(decode_journal_batch(bad,header()).error,JournalFormatError::UnsupportedFlags);
    auto file=encode_journal_file_header({{"g"},{1},journal_max_record_payload,journal_max_batch_bytes});put_u32(file,20,1);fix_crc(file,0,192,188);
    CHECK_EQ(decode_journal_file_header(file).error,JournalFormatError::UnsupportedFlags);
}
TEST_CASE(JOURNAL_FORMAT_header_limits_are_enforced_by_validate_encode_and_decode){
    auto source=batch({1});
    const auto one_record_three_bytes=header_limits(3,journal_max_batch_bytes);
    CHECK_EQ(validate_journal_batch(source,one_record_three_bytes),JournalFormatError::PayloadTooLarge);
    const auto exact_payload=header_limits(4,journal_max_batch_bytes);
    CHECK_EQ(validate_journal_batch(source,exact_payload),JournalFormatError::None);
    const auto exact_record_bytes=header_limits(4,journal_record_header_size+4);
    CHECK_EQ(validate_journal_batch(source,exact_record_bytes),JournalFormatError::None);
    const auto one_short=header_limits(4,journal_record_header_size+3);
    CHECK_EQ(validate_journal_batch(source,one_short),JournalFormatError::BatchTooLarge);
    const auto encoded=encode_journal_batch(source,one_record_three_bytes);CHECK_EQ(encoded.error,JournalFormatError::PayloadTooLarge);
    CHECK_EQ(decode_journal_batch(encode_journal_batch(source,header()).bytes,one_record_three_bytes).error,JournalFormatError::PayloadTooLarge);
    JournalFileHeader header{{"g"},{1},4,journal_record_header_size+4};
    const auto decoded=decode_journal_file_header(encode_journal_file_header(header));CHECK_EQ(decoded.error,JournalFormatError::None);
    const auto limits=journal_limits(decoded.header);CHECK_EQ(limits.max_record_payload,4U);CHECK_EQ(limits.max_batch_bytes,journal_record_header_size+4);
}
TEST_CASE(JOURNAL_FORMAT_record_type_schema_and_sequence_overflow_are_rejected){
    auto source=batch({1});source.records[0].type=static_cast<JournalRecordType>(99);
    CHECK_EQ(validate_journal_batch(source,header()),JournalFormatError::InvalidRecordType);
    source=batch({1});source.records[0].schema_version=0;
    CHECK_EQ(validate_journal_batch(source,header()),JournalFormatError::InvalidLength);
    source=batch({std::numeric_limits<std::uint64_t>::max(),std::numeric_limits<std::uint64_t>::max()},1,std::numeric_limits<std::uint64_t>::max()-1);
    CHECK_EQ(validate_journal_batch(source,header()),JournalFormatError::IntegerOverflow);
    source=batch({1});source.batch={0};CHECK_EQ(validate_journal_batch(source,header()),JournalFormatError::InvalidSequence);
}
TEST_CASE(JOURNAL_FORMAT_exact_record_count_boundary_is_accepted){
    JournalBatch source;source.writer=writer();source.batch={1};source.previous_last={0};
    source.records.resize(journal_max_records_per_batch);
    for(std::size_t i=0;i<source.records.size();++i)source.records[i]={JournalRecordType::TxInput,1,{static_cast<std::uint64_t>(i+1)}, {}};
    CHECK_EQ(validate_journal_batch(source,header()),JournalFormatError::None);
}
TEST_CASE(JOURNAL_FORMAT_maximum_batch_number_is_representable_without_wrap){
    const auto maximum=std::numeric_limits<std::uint64_t>::max();
    auto source=batch({1},maximum,0);CHECK_EQ(validate_journal_batch(source,header()),JournalFormatError::None);
    const auto encoded=encode_journal_batch(source,header());CHECK_EQ(encoded.error,JournalFormatError::None);
    const auto decoded=decode_journal_batch(encoded.bytes,header());CHECK_EQ(decoded.error,JournalFormatError::None);
    CHECK_EQ(decoded.batch.batch.value,maximum);
}
TEST_CASE(JOURNAL_FORMAT_record_and_trailer_flags_reserved_are_rejected){
    auto encoded=encode_journal_batch(batch({1}),header()).bytes;
    auto variant=encoded;put_u16(variant,journal_batch_header_size+8,1);fix_crc(variant,journal_batch_header_size,32,journal_batch_header_size+28);repair_record_crcs(variant);
    CHECK_EQ(decode_journal_batch(variant,header()).error,JournalFormatError::UnsupportedFlags);
    variant=encoded;put_u16(variant,journal_batch_header_size+10,1);fix_crc(variant,journal_batch_header_size,32,journal_batch_header_size+28);repair_record_crcs(variant);
    CHECK_EQ(decode_journal_batch(variant,header()).error,JournalFormatError::UnsupportedFlags);
    variant=encoded;const auto records_bytes=get_u32(variant,64);const auto trailer=journal_batch_header_size+records_bytes;
    variant[trailer+56]=std::byte{1};fix_crc(variant,trailer,64,trailer+52);
    CHECK_EQ(decode_journal_batch(variant,header()).error,JournalFormatError::UnsupportedFlags);
}
TEST_CASE(JOURNAL_FORMAT_decode_rejects_unknown_record_type_and_schema_zero){
    auto encoded=encode_journal_batch(batch({1}),header()).bytes;
    auto variant=encoded;put_u16(variant,journal_batch_header_size+4,99);fix_crc(variant,journal_batch_header_size,32,journal_batch_header_size+28);repair_record_crcs(variant);
    CHECK_EQ(decode_journal_batch(variant,header()).error,JournalFormatError::InvalidRecordType);
    variant=encoded;put_u16(variant,journal_batch_header_size+6,0);fix_crc(variant,journal_batch_header_size,32,journal_batch_header_size+28);repair_record_crcs(variant);
    CHECK_EQ(decode_journal_batch(variant,header()).error,JournalFormatError::InvalidLength);
}
TEST_CASE(JOURNAL_FORMAT_journal_id_padding_and_old_header_size_are_rejected){
    auto encoded=encode_journal_batch(batch({1}),header()).bytes;
    auto variant=encoded;const auto journal_length=get_u32(variant,68);variant[72+journal_length]=std::byte{1};fix_crc(variant,0,journal_batch_header_size,journal_batch_header_size-8);
    CHECK_EQ(decode_journal_batch(variant,header()).error,JournalFormatError::UnsupportedFlags);
    variant=encoded;put_u32(variant,12,80);CHECK_EQ(decode_journal_batch(variant,header()).error,JournalFormatError::InvalidLength);
}
TEST_CASE(JOURNAL_FORMAT_old_80b_header_and_invalid_header_limits_are_rejected){
    constexpr std::size_t old_header=80;
    constexpr std::size_t payload_bytes=4;
    const std::size_t record_bytes=journal_record_header_size+payload_bytes;
    std::vector<std::byte> old(old_header+record_bytes+journal_batch_trailer_size,std::byte{0});
    put_text(old,0,"P03BAT1");put_u32(old,8,journal_wire_version);put_u32(old,12,old_header);
    put_u32(old,16,0);put_u32(old,20,1);put_u64(old,24,1);put_u64(old,32,1);put_u64(old,40,1);put_u64(old,48,1);
    put_u64(old,56,0);put_u32(old,64,record_bytes);put_u32(old,68,0);fix_crc(old,0,old_header,72);
    const auto record=old_header;put_text(old,record,"REC1");put_u16(old,record+4,1);put_u16(old,record+6,1);
    put_u16(old,record+8,0);put_u16(old,record+10,0);put_u64(old,record+12,1);put_u32(old,record+20,payload_bytes);
    std::vector<std::byte> payload_bytes_value(payload_bytes,std::byte{0x5a});
    put_u32(old,record+24,journal_crc32(payload_bytes_value));fix_crc(old,record,journal_record_header_size,record+28);
    for(std::size_t i=0;i<payload_bytes;++i)old[record+journal_record_header_size+i]=payload_bytes_value[i];
    const auto trailer=old_header+record_bytes;put_text(old,trailer,"P03END1");put_u32(old,trailer+8,journal_wire_version);
    put_u32(old,trailer+12,journal_batch_trailer_size);put_u64(old,trailer+16,1);put_u64(old,trailer+24,1);
    put_u64(old,trailer+32,1);put_u32(old,trailer+40,1);put_u32(old,trailer+44,record_bytes);
    put_u32(old,trailer+48,journal_crc32(std::span<const std::byte>(old).subspan(old_header,record_bytes)));
    fix_crc(old,trailer,journal_batch_trailer_size,trailer+52);
    CHECK_EQ(decode_journal_batch(old,header()).error,JournalFormatError::InvalidLength);
    JournalFileHeader bad{{"g"},{1},0,journal_max_batch_bytes};
    CHECK(encode_journal_file_header(bad).empty());
    bad.max_record_payload=journal_max_record_payload+1;
    CHECK(encode_journal_file_header(bad).empty());
}
TEST_CASE(JOURNAL_FORMAT_file_header_journal_id_padding_must_be_zero){
    auto encoded=encode_journal_file_header(header());
    const auto length=get_u32(encoded,16);encoded[40+length]=std::byte{1};
    fix_crc(encoded,0,journal_file_header_size,journal_file_header_size-4);
    CHECK_EQ(decode_journal_file_header(encoded).error,JournalFormatError::UnsupportedFlags);
}
