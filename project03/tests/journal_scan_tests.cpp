#include "test.hpp"
#include "p03/journal_scan.hpp"
#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <initializer_list>
#include <limits>
#include <span>
#include <string>
#include <string_view>
#include <vector>
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

using namespace p03;
namespace {
JournalIdentity identity(){return {{"c3r1.scan.journal"},{1}};}
JournalFileHeader header(){
    return {identity().journal,identity().writer_epoch,
        journal_max_record_payload,journal_max_batch_bytes};
}
JournalBatch batch(std::uint64_t sequence,std::uint64_t batch_no,std::uint64_t previous){
    JournalBatch result;
    result.writer=identity();
    result.batch={batch_no};
    result.previous_last={previous};
    result.records.push_back({JournalRecordType::TxInput,1,{sequence},
        std::vector<std::byte>(4,std::byte{1})});
    return result;
}
struct TempDir {
    std::filesystem::path path;
    TempDir(){
        static std::size_t serial{};
        const auto stamp=std::chrono::steady_clock::now().time_since_epoch().count();
        path=std::filesystem::temp_directory_path()/("p03_r1_"+std::to_string(stamp)+"_"+std::to_string(++serial));
        std::filesystem::create_directory(path);
    }
    ~TempDir(){std::error_code ec;std::filesystem::remove_all(path,ec);}
};
std::vector<std::byte> read_all(const std::filesystem::path& path){
    std::ifstream in(path,std::ios::binary|std::ios::ate);
    if(!in)return {};
    const auto size=in.tellg();
    in.seekg(0);
    std::vector<std::byte> bytes(static_cast<std::size_t>(size));
    in.read(reinterpret_cast<char*>(bytes.data()),size);
    return bytes;
}
void write_all(const std::filesystem::path& path,const std::vector<std::byte>& bytes){
    std::ofstream out(path,std::ios::binary|std::ios::trunc);
    out.write(reinterpret_cast<const char*>(bytes.data()),
        static_cast<std::streamsize>(bytes.size()));
}
std::vector<std::byte> header_bytes(){
    return encode_journal_file_header(header());
}
std::vector<std::byte> make_bytes(std::initializer_list<JournalBatch> batches){
    auto output=header_bytes();
    for(const auto& value:batches){
        const auto encoded=encode_journal_batch(value,header());
        CHECK_EQ(encoded.error,JournalFormatError::None);
        output.insert(output.end(),encoded.bytes.begin(),encoded.bytes.end());
    }
    return output;
}
std::uint32_t get_u32(const std::vector<std::byte>& bytes,std::size_t offset){
    std::uint32_t value{};
    for(int i=0;i<4;++i)value|=static_cast<std::uint32_t>(std::to_integer<unsigned>(bytes[offset+static_cast<std::size_t>(i)]))<<(8*i);
    return value;
}
void set_u32(std::vector<std::byte>& bytes,std::size_t offset,std::uint32_t value){
    for(int i=0;i<4;++i)bytes[offset+static_cast<std::size_t>(i)]=
        static_cast<std::byte>((value>>(8*i))&0xFFU);
}
void recompute_crc(std::vector<std::byte>& bytes,std::size_t start,std::size_t size,std::size_t crc_offset){
    set_u32(bytes,start+crc_offset,0);
    const auto crc=journal_crc32(std::span<const std::byte>(bytes.data()+start,size));
    set_u32(bytes,start+crc_offset,crc);
}
void patch_batch_journal(std::vector<std::byte>& bytes,std::size_t batch_start,std::string_view journal){
    const auto length=get_u32(bytes,batch_start+68);
    CHECK_EQ(static_cast<std::size_t>(length),journal.size());
    for(std::size_t i=0;i<journal.size();++i)
        bytes[batch_start+72+i]=static_cast<std::byte>(static_cast<unsigned char>(journal[i]));
    set_u32(bytes,batch_start+journal_batch_header_size-8,0);
    const auto crc=journal_crc32(std::span<const std::byte>(
        bytes.data()+batch_start,journal_batch_header_size));
    set_u32(bytes,batch_start+journal_batch_header_size-8,crc);
}
struct FakeScanSource final : detail::JournalScanSource {
    std::vector<std::byte> bytes;
    std::size_t chunk{std::numeric_limits<std::size_t>::max()};
    std::size_t fail_read_call{};
    bool zero_first{};
    bool unstable{};
    std::size_t calls{},position{};
    std::uint32_t error{7};
    bool size(std::uint64_t& value,std::uint32_t& os_error) override {
        value=bytes.size();
        os_error=0;
        return true;
    }
    bool read(std::span<std::byte> out,std::size_t& read,std::uint32_t& os_error) override {
        ++calls;
        if(fail_read_call && calls==fail_read_call){read=0;os_error=error;return false;}
        if(zero_first && calls==1){read=0;os_error=0;return true;}
        const auto remaining=bytes.size()-position;
        const auto count=std::min({out.size(),chunk,remaining});
        std::copy_n(bytes.begin()+static_cast<std::ptrdiff_t>(position),count,out.begin());
        position+=count;
        read=count;
        os_error=0;
        return true;
    }
    bool stable() override {return !unstable;}
};
void check_no_verified(const JournalScanResult& result){
    CHECK(!result.header_ok || result.status!=JournalScanStatus::Clean);
    CHECK(!result.last_verified_boundary);
    CHECK_EQ(result.verified_sequence,std::uint64_t{0});
    CHECK_EQ(result.verified_batches,std::size_t{0});
    CHECK(!result.r2_eligible);
}
}
TEST_CASE(JOURNAL_SCAN_empty_header){
    const auto result=journal_scan_bytes(header_bytes());
    CHECK_EQ(result.status,JournalScanStatus::Empty);
    CHECK(result.header_ok);
    CHECK(result.r2_eligible);
    CHECK_EQ(result.identity.journal,identity().journal);
    CHECK_EQ(result.identity.writer_epoch,identity().writer_epoch);
    CHECK_EQ(result.verified_batches,std::size_t{0});
    CHECK_EQ(result.verified_sequence,std::uint64_t{0});
    CHECK(!result.last_verified_boundary);
    CHECK_EQ(result.complete_bytes,journal_file_header_size);
    CHECK_EQ(result.tail,JournalScanTail::None);
}
TEST_CASE(JOURNAL_SCAN_single_batch){
    const auto bytes=make_bytes({batch(1,1,0)});
    const auto result=journal_scan_bytes(bytes);
    CHECK_EQ(result.status,JournalScanStatus::Clean);
    CHECK_EQ(result.verified_batches,std::size_t{1});
    CHECK_EQ(result.verified_sequence,std::uint64_t{1});
    CHECK(result.last_verified_boundary);
    if(result.last_verified_boundary){
        CHECK_EQ(result.last_verified_boundary->batch.value,std::uint64_t{1});
        CHECK_EQ(result.last_verified_boundary->last.value,std::uint64_t{1});
    }
    CHECK_EQ(result.complete_bytes,bytes.size());
    CHECK(result.r2_eligible);
}
TEST_CASE(JOURNAL_SCAN_multi_batch){
    const auto bytes=make_bytes({batch(1,1,0),batch(2,2,1),batch(3,3,2)});
    const auto result=journal_scan_bytes(bytes);
    CHECK_EQ(result.status,JournalScanStatus::Clean);
    CHECK_EQ(result.verified_batches,std::size_t{3});
    CHECK_EQ(result.verified_sequence,std::uint64_t{3});
    CHECK_EQ(result.complete_bytes,bytes.size());
    CHECK(result.r2_eligible);
}
TEST_CASE(JOURNAL_SCAN_header_truncated){
    auto bytes=header_bytes();
    bytes.resize(10);
    const auto result=journal_scan_bytes(bytes);
    CHECK_EQ(result.status,JournalScanStatus::InvalidHeader);
    CHECK(result.first_failure);
    if(result.first_failure)CHECK_EQ(result.first_failure->format_error,JournalFormatError::Truncated);
    check_no_verified(result);
}
TEST_CASE(JOURNAL_SCAN_header_magic){
    auto bytes=header_bytes();
    bytes[0]=std::byte{0x58};
    const auto result=journal_scan_bytes(bytes);
    CHECK_EQ(result.status,JournalScanStatus::InvalidHeader);
    if(result.first_failure)CHECK_EQ(result.first_failure->format_error,JournalFormatError::InvalidMagic);
    check_no_verified(result);
}
TEST_CASE(JOURNAL_SCAN_header_version){
    auto bytes=header_bytes();
    set_u32(bytes,8,2);
    const auto result=journal_scan_bytes(bytes);
    CHECK_EQ(result.status,JournalScanStatus::InvalidHeader);
    if(result.first_failure)CHECK_EQ(result.first_failure->format_error,JournalFormatError::UnsupportedVersion);
    check_no_verified(result);
}
TEST_CASE(JOURNAL_SCAN_header_crc){
    auto bytes=header_bytes();
    bytes[188]^=std::byte{0xFF};
    const auto result=journal_scan_bytes(bytes);
    CHECK_EQ(result.status,JournalScanStatus::InvalidHeader);
    if(result.first_failure)CHECK_EQ(result.first_failure->format_error,JournalFormatError::ChecksumMismatch);
    check_no_verified(result);
}
TEST_CASE(JOURNAL_SCAN_record_length){
    auto bytes=make_bytes({batch(1,1,0)});
    set_u32(bytes,journal_file_header_size+journal_batch_header_size+20,0xFFFFFFFFU);
    recompute_crc(bytes,journal_file_header_size+journal_batch_header_size,
        journal_record_header_size,journal_record_header_size-4);
    const auto result=journal_scan_bytes(bytes);
    CHECK_EQ(result.status,JournalScanStatus::Corrupt);
    if(result.first_failure)CHECK_EQ(result.first_failure->format_error,JournalFormatError::PayloadTooLarge);
    CHECK_EQ(result.verified_batches,std::size_t{0});
    CHECK_EQ(result.complete_bytes,journal_file_header_size);
    CHECK(!result.r2_eligible);
}
TEST_CASE(JOURNAL_SCAN_record_crc){
    auto bytes=make_bytes({batch(1,1,0)});
    bytes[journal_file_header_size+journal_batch_header_size+journal_record_header_size]^=std::byte{0xFF};
    const auto result=journal_scan_bytes(bytes);
    CHECK_EQ(result.status,JournalScanStatus::Corrupt);
    if(result.first_failure)CHECK_EQ(result.first_failure->format_error,JournalFormatError::ChecksumMismatch);
    CHECK_EQ(result.verified_batches,std::size_t{0});
    CHECK(!result.r2_eligible);
}
TEST_CASE(JOURNAL_SCAN_partial_trailer){
    auto bytes=make_bytes({batch(1,1,0)});
    bytes.resize(bytes.size()-10);
    const auto result=journal_scan_bytes(bytes);
    CHECK_EQ(result.status,JournalScanStatus::TailIncomplete);
    CHECK_EQ(result.tail,JournalScanTail::IncompleteFinal);
    CHECK_EQ(result.verified_batches,std::size_t{0});
    CHECK_EQ(result.complete_bytes,journal_file_header_size);
    CHECK(result.r2_eligible);
}
TEST_CASE(JOURNAL_SCAN_partial_record){
    auto bytes=make_bytes({batch(1,1,0)});
    bytes.resize(journal_file_header_size+journal_batch_header_size+40);
    const auto result=journal_scan_bytes(bytes);
    CHECK_EQ(result.status,JournalScanStatus::TailIncomplete);
    CHECK_EQ(result.verified_batches,std::size_t{0});
    CHECK_EQ(result.complete_bytes,journal_file_header_size);
}
TEST_CASE(JOURNAL_SCAN_partial_tail_preserves_verified_prefix){
    const auto one=encode_journal_batch(batch(1,1,0),header()).bytes.size();
    auto bytes=make_bytes({batch(1,1,0),batch(2,2,1),batch(3,3,2)});
    bytes.resize(bytes.size()-1);
    const auto result=journal_scan_bytes(bytes);
    CHECK_EQ(result.status,JournalScanStatus::TailIncomplete);
    CHECK_EQ(result.verified_batches,std::size_t{2});
    CHECK_EQ(result.verified_sequence,std::uint64_t{2});
    CHECK_EQ(result.complete_bytes,journal_file_header_size+2*one);
    CHECK(result.r2_eligible);
}
TEST_CASE(JOURNAL_SCAN_middle_corruption){
    auto bytes=make_bytes({batch(1,1,0),batch(2,2,1)});
    bytes[journal_file_header_size+journal_batch_header_size+journal_record_header_size]^=std::byte{0xFF};
    const auto result=journal_scan_bytes(bytes);
    CHECK_EQ(result.status,JournalScanStatus::Corrupt);
    CHECK_EQ(result.tail,JournalScanTail::Corruption);
    CHECK_EQ(result.verified_batches,std::size_t{0});
    CHECK_EQ(result.complete_bytes,journal_file_header_size);
    CHECK(!result.r2_eligible);
}
TEST_CASE(JOURNAL_SCAN_sequence_gap){
    auto bytes=make_bytes({batch(1,1,0),batch(2,3,1)});
    const auto result=journal_scan_bytes(bytes);
    CHECK_EQ(result.status,JournalScanStatus::SequenceGap);
    CHECK_EQ(result.verified_batches,std::size_t{1});
    CHECK_EQ(result.verified_sequence,std::uint64_t{1});
    CHECK(!result.r2_eligible);
}
TEST_CASE(JOURNAL_SCAN_sequence_duplicate){
    auto bytes=make_bytes({batch(1,1,0),batch(1,1,0)});
    const auto result=journal_scan_bytes(bytes);
    CHECK_EQ(result.status,JournalScanStatus::DuplicateSequence);
    CHECK_EQ(result.verified_batches,std::size_t{1});
    CHECK(!result.r2_eligible);
}
TEST_CASE(JOURNAL_SCAN_sequence_conflict){
    JournalBatch conflict;
    conflict.writer=identity();
    conflict.batch={1};
    conflict.previous_last={0};
    conflict.records.push_back({JournalRecordType::TxInput,1,{1},std::vector<std::byte>(4,std::byte{1})});
    conflict.records.push_back({JournalRecordType::TxInput,1,{2},std::vector<std::byte>(4,std::byte{1})});
    auto bytes=make_bytes({batch(1,1,0),conflict});
    const auto result=journal_scan_bytes(bytes);
    CHECK_EQ(result.status,JournalScanStatus::SequenceConflict);
    CHECK_EQ(result.verified_batches,std::size_t{1});
    CHECK(!result.r2_eligible);
}
TEST_CASE(JOURNAL_SCAN_identity_mismatch){
    auto bytes=make_bytes({batch(1,1,0),batch(2,2,1)});
    const auto second=journal_file_header_size+static_cast<std::size_t>(
        encode_journal_batch(batch(1,1,0),header()).bytes.size());
    patch_batch_journal(bytes,second,"c3r1.evil.journal");
    const auto result=journal_scan_bytes(bytes);
    CHECK_EQ(result.status,JournalScanStatus::IdentityMismatch);
    CHECK_EQ(result.verified_batches,std::size_t{1});
    CHECK(!result.r2_eligible);
}
TEST_CASE(JOURNAL_SCAN_epoch_mismatch){
    auto second=batch(2,2,1);
    second.writer.writer_epoch={2};
    auto bytes=make_bytes({batch(1,1,0),second});
    const auto result=journal_scan_bytes(bytes);
    CHECK_EQ(result.status,JournalScanStatus::EpochMismatch);
    CHECK_EQ(result.verified_batches,std::size_t{1});
    CHECK(!result.r2_eligible);
}
TEST_CASE(JOURNAL_SCAN_large_batch_length){
    auto bytes=make_bytes({batch(1,1,0)});
    set_u32(bytes,journal_file_header_size+64,0xFFFFFFFFU);
    recompute_crc(bytes,journal_file_header_size,journal_batch_header_size,journal_batch_header_size-8);
    const auto result=journal_scan_bytes(bytes);
    CHECK_EQ(result.status,JournalScanStatus::Corrupt);
    if(result.first_failure)CHECK_EQ(result.first_failure->format_error,JournalFormatError::BatchTooLarge);
    CHECK_EQ(result.verified_batches,std::size_t{0});
    CHECK(!result.r2_eligible);
}
TEST_CASE(JOURNAL_SCAN_read_error){
    FakeScanSource source;
    source.bytes=make_bytes({batch(1,1,0)});
    source.fail_read_call=1;
    const auto result=detail::journal_scan_source(source,JournalScanLimits{});
    CHECK_EQ(result.status,JournalScanStatus::ReadFailed);
    CHECK(result.first_failure);
    if(result.first_failure)CHECK_EQ(result.first_failure->os_error,std::uint32_t{7});
    check_no_verified(result);
}
TEST_CASE(JOURNAL_SCAN_zero_progress){
    FakeScanSource source;
    source.bytes=make_bytes({batch(1,1,0)});
    source.zero_first=true;
    const auto result=detail::journal_scan_source(source,JournalScanLimits{});
    CHECK_EQ(result.status,JournalScanStatus::ZeroProgress);
    check_no_verified(result);
}
TEST_CASE(JOURNAL_SCAN_short_reads){
    FakeScanSource source;
    source.bytes=make_bytes({batch(1,1,0)});
    source.chunk=1;
    const auto result=detail::journal_scan_source(source,JournalScanLimits{});
    CHECK_EQ(result.status,JournalScanStatus::Clean);
    CHECK_EQ(result.verified_batches,std::size_t{1});
    CHECK(source.calls>1U);
}
TEST_CASE(JOURNAL_SCAN_unstable_input){
    FakeScanSource source;
    source.bytes=make_bytes({batch(1,1,0)});
    source.unstable=true;
    const auto result=detail::journal_scan_source(source,JournalScanLimits{});
    CHECK_EQ(result.status,JournalScanStatus::UnstableInput);
    check_no_verified(result);
}
TEST_CASE(JOURNAL_SCAN_file_too_large){
    FakeScanSource source;
    source.bytes=make_bytes({batch(1,1,0)});
    JournalScanLimits limits;
    limits.max_file_bytes=source.bytes.size()-1;
    const auto result=detail::journal_scan_source(source,limits);
    CHECK_EQ(result.status,JournalScanStatus::FileTooLarge);
    CHECK_EQ(source.calls,std::size_t{0});
    check_no_verified(result);
}
TEST_CASE(JOURNAL_SCAN_real_file_readonly_and_repeatable){
    TempDir temp;
    const auto path=temp.path/"scan.journal";
    const auto bytes=make_bytes({batch(1,1,0),batch(2,2,1)});
    write_all(path,bytes);
    CHECK(SetFileAttributesW(path.c_str(),FILE_ATTRIBUTE_READONLY)!=FALSE);
    const auto before=read_all(path);
    const auto first=journal_scan_file(path);
    const auto second=journal_scan_file(path);
    const auto after=read_all(path);
    CHECK_EQ(first.status,JournalScanStatus::Clean);
    CHECK_EQ(first.verified_batches,std::size_t{2});
    CHECK_EQ(first.verified_sequence,std::uint64_t{2});
    CHECK(before==after);
    CHECK_EQ(first.status,second.status);
    CHECK_EQ(first.verified_batches,second.verified_batches);
    CHECK_EQ(first.verified_sequence,second.verified_sequence);
    CHECK_EQ(first.complete_bytes,second.complete_bytes);
    CHECK_EQ(first.scanned_bytes,second.scanned_bytes);
    CHECK(SetFileAttributesW(path.c_str(),FILE_ATTRIBUTE_NORMAL)!=FALSE);
}
TEST_CASE(JOURNAL_SCAN_missing_file_is_read_failure){
    TempDir temp;
    const auto result=journal_scan_file(temp.path/"missing.journal");
    CHECK_EQ(result.status,JournalScanStatus::ReadFailed);
    check_no_verified(result);
}
