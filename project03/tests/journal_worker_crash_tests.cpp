#include "test.hpp"
#include "p03/journal_format.hpp"
#include "p03/journal_scan.hpp"
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <span>
#include <string>
#include <thread>
#include <utility>
#include <vector>
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

using namespace p03;
namespace {
JournalIdentity identity(){return {{"c3e3.crash.journal"},{1}};}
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
        path=std::filesystem::temp_directory_path()/("p03_c3e3_"+std::to_string(stamp)+"_"+std::to_string(++serial));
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
std::filesystem::path executable_directory(){
    std::wstring buffer(32768,L'\0');
    const DWORD length=GetModuleFileNameW(nullptr,buffer.data(),static_cast<DWORD>(buffer.size()));
    if(length==0 || length>=buffer.size())return {};
    buffer.resize(length);
    return std::filesystem::path(buffer).parent_path();
}
std::wstring quote_path(const std::filesystem::path& path){
    const std::wstring value=path.wstring();
    std::wstring quoted=L"\"";
    for(wchar_t ch:value){if(ch==L'"')quoted+=L'\\';quoted+=ch;}
    quoted+=L"\"";
    return quoted;
}
std::wstring quote_ascii(const std::string& value){
    std::wstring quoted=L"\"";
    for(unsigned char ch:value)quoted+=static_cast<wchar_t>(ch);
    quoted+=L"\"";
    return quoted;
}
struct ChildProcess {
    PROCESS_INFORMATION info{};
    bool active{};
    DWORD exit_code{};
    ~ChildProcess(){terminate();}
    bool start(const std::filesystem::path& executable,const std::wstring& command){
        STARTUPINFOW startup{};
        startup.cb=sizeof(startup);
        std::wstring mutable_command=command;
        if(!CreateProcessW(executable.c_str(),mutable_command.data(),nullptr,nullptr,FALSE,
            CREATE_NO_WINDOW,nullptr,nullptr,&startup,&info))return false;
        active=true;
        return true;
    }
    bool wait_for_phase(const std::filesystem::path& phase,const std::string& expected,DWORD timeout_ms){
        const auto deadline=std::chrono::steady_clock::now()+std::chrono::milliseconds(timeout_ms);
        while(std::chrono::steady_clock::now()<deadline){
            if(WaitForSingleObject(info.hProcess,0)==WAIT_OBJECT_0)return false;
            std::ifstream input(phase,std::ios::binary);
            std::string content;
            if(std::getline(input,content) && content==expected)return true;
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        return false;
    }
    void terminate(){
        if(!active)return;
        if(WaitForSingleObject(info.hProcess,0)!=WAIT_OBJECT_0)TerminateProcess(info.hProcess,0xC3E0);
        WaitForSingleObject(info.hProcess,5000);
        GetExitCodeProcess(info.hProcess,&exit_code);
        CloseHandle(info.hThread);
        CloseHandle(info.hProcess);
        active=false;
    }
};
struct ChildRun {
    std::vector<std::byte> bytes;
    DWORD exit_code{};
    bool completed{};
};
ChildRun run_worker_crash(const std::filesystem::path& path,const std::string& scenario){
    ChildRun run;
    const auto child=executable_directory()/L"p03_journal_worker_crash_probe.exe";
    CHECK(std::filesystem::exists(child));
    const auto phase=path.parent_path()/(path.filename().wstring()+L".phase");
    ChildProcess process;
    const std::wstring command=quote_path(child)+L" "+quote_path(path)+L" "+
        quote_ascii(scenario)+L" "+quote_path(phase);
    if(!process.start(child,command)){CHECK(false);return run;}
    if(!process.wait_for_phase(phase,scenario,10000)){
        CHECK(false);
        process.terminate();
        run.bytes=read_all(path);
        run.exit_code=process.exit_code;
        return run;
    }
    process.terminate();
    run.bytes=read_all(path);
    run.exit_code=process.exit_code;
    run.completed=true;
    CHECK_EQ(run.exit_code,static_cast<DWORD>(0xC3E0));
    return run;
}
struct Scan {
    bool header_ok{};
    JournalFileHeader header;
    std::vector<JournalBatchBoundary> batches;
    std::size_t complete_bytes{};
    JournalFormatError stop_error{JournalFormatError::None};
    std::size_t stop_offset{};
};
// Test-only read-only prefix scan using the production decoder. This is not a
// production Recovery Scanner and makes no recovery/certificate claim.
Scan scan_journal(const std::vector<std::byte>& bytes){
    Scan result;
    if(bytes.size()<journal_file_header_size){
        result.stop_error=JournalFormatError::Truncated;
        return result;
    }
    const auto decoded=decode_journal_file_header(
        std::span<const std::byte>(bytes.data(),journal_file_header_size));
    if(decoded.error!=JournalFormatError::None){
        result.stop_error=decoded.error;
        return result;
    }
    result.header_ok=true;
    result.header=decoded.header;
    std::size_t offset=journal_file_header_size;
    while(offset<bytes.size()){
        const auto decoded_batch=decode_journal_batch(
            std::span<const std::byte>(bytes.data()+offset,bytes.size()-offset),decoded.header);
        if(decoded_batch.error!=JournalFormatError::None){
            result.stop_error=decoded_batch.error;
            result.stop_offset=offset;
            break;
        }
        if(decoded_batch.consumed==0){
            result.stop_error=JournalFormatError::Truncated;
            result.stop_offset=offset;
            break;
        }
        if(!result.batches.empty()){
            const auto& previous=result.batches.back();
            if(decoded_batch.boundary.batch.value!=previous.batch.value+1 ||
               decoded_batch.boundary.previous_last.value!=previous.last.value){
                result.stop_error=JournalFormatError::InvalidSequence;
                result.stop_offset=offset;
                break;
            }
        }
        result.batches.push_back(decoded_batch.boundary);
        offset+=decoded_batch.consumed;
    }
    result.complete_bytes=offset;
    return result;
}
void check_header(const Scan& scan){
    CHECK(scan.header_ok);
    CHECK(scan.header.journal==identity().journal);
    CHECK_EQ(scan.header.created_writer_epoch.value,identity().writer_epoch.value);
}
void check_batch_identity(const Scan& scan){
    for(const auto& boundary:scan.batches)CHECK(boundary.writer==identity());
}
std::size_t encoded_batch_size(){
    const auto encoded=encode_journal_batch(batch(1,1,0),header());
    CHECK_EQ(encoded.error,JournalFormatError::None);
    return encoded.bytes.size();
}
void check_r1_scan(const std::vector<std::byte>& bytes,JournalScanStatus status,std::size_t batches){
    const auto result=journal_scan_bytes(bytes);
    CHECK_EQ(result.status,status);
    CHECK_EQ(result.verified_batches,batches);
    CHECK_EQ(result.verified_sequence,static_cast<std::uint64_t>(batches));
    CHECK_EQ(result.r2_eligible,status==JournalScanStatus::Clean ||
        status==JournalScanStatus::Empty || status==JournalScanStatus::TailIncomplete);
    if(batches==0)CHECK(!result.last_verified_boundary);
    else CHECK(result.last_verified_boundary);
}
}
TEST_CASE(JOURNAL_WORKER_crash_admission_only){
    TempDir temp;
    const auto path=temp.path/"admission_only.journal";
    const auto run=run_worker_crash(path,"admission_only");
    check_r1_scan(run.bytes,JournalScanStatus::Empty,0);
    const auto scan=scan_journal(run.bytes);
    check_header(scan);
    CHECK_EQ(scan.batches.size(),std::size_t{0});
    CHECK_EQ(scan.stop_error,JournalFormatError::None);
    CHECK_EQ(run.bytes.size(),journal_file_header_size);
}
TEST_CASE(JOURNAL_WORKER_crash_partial_record){
    TempDir temp;
    const auto path=temp.path/"partial_record.journal";
    const auto run=run_worker_crash(path,"partial_record");
    check_r1_scan(run.bytes,JournalScanStatus::TailIncomplete,0);
    const auto scan=scan_journal(run.bytes);
    check_header(scan);
    CHECK_EQ(scan.batches.size(),std::size_t{0});
    CHECK(scan.stop_error!=JournalFormatError::None);
    CHECK_EQ(scan.stop_offset,journal_file_header_size);
    CHECK_EQ(scan.complete_bytes,journal_file_header_size);
    CHECK_EQ(run.bytes.size(),journal_file_header_size+journal_batch_header_size+5);
}
TEST_CASE(JOURNAL_WORKER_crash_partial_trailer){
    TempDir temp;
    const auto path=temp.path/"partial_trailer.journal";
    const auto run=run_worker_crash(path,"partial_trailer");
    check_r1_scan(run.bytes,JournalScanStatus::TailIncomplete,0);
    const auto scan=scan_journal(run.bytes);
    check_header(scan);
    CHECK_EQ(scan.batches.size(),std::size_t{0});
    CHECK(scan.stop_error!=JournalFormatError::None);
    CHECK_EQ(scan.stop_offset,journal_file_header_size);
    CHECK_EQ(scan.complete_bytes,journal_file_header_size);
    CHECK_EQ(run.bytes.size(),
        journal_file_header_size+encoded_batch_size()-journal_batch_trailer_size+10);
}
TEST_CASE(JOURNAL_WORKER_crash_batch_written_no_sync){
    TempDir temp;
    const auto path=temp.path/"batch_written_no_sync.journal";
    const auto run=run_worker_crash(path,"batch_written_no_sync");
    check_r1_scan(run.bytes,JournalScanStatus::Clean,1);
    const auto scan=scan_journal(run.bytes);
    check_header(scan);
    CHECK_EQ(scan.batches.size(),std::size_t{1});
    CHECK_EQ(scan.stop_error,JournalFormatError::None);
    CHECK_EQ(scan.complete_bytes,run.bytes.size());
    CHECK_EQ(run.bytes.size(),journal_file_header_size+encoded_batch_size());
    if(!scan.batches.empty())CHECK_EQ(scan.batches.front().batch.value,std::uint64_t{1});
    check_batch_identity(scan);
}
TEST_CASE(JOURNAL_WORKER_crash_synced_before_publish){
    TempDir temp;
    const auto path=temp.path/"synced_before_publish.journal";
    const auto run=run_worker_crash(path,"synced_before_publish");
    check_r1_scan(run.bytes,JournalScanStatus::Clean,1);
    const auto scan=scan_journal(run.bytes);
    check_header(scan);
    CHECK_EQ(scan.batches.size(),std::size_t{1});
    CHECK_EQ(scan.stop_error,JournalFormatError::None);
    CHECK_EQ(run.bytes.size(),journal_file_header_size+encoded_batch_size());
    check_batch_identity(scan);
}
TEST_CASE(JOURNAL_WORKER_crash_durable_published_no_ack){
    TempDir temp;
    const auto path=temp.path/"durable_published_no_ack.journal";
    const auto run=run_worker_crash(path,"durable_published_no_ack");
    check_r1_scan(run.bytes,JournalScanStatus::Clean,1);
    const auto scan=scan_journal(run.bytes);
    check_header(scan);
    CHECK_EQ(scan.batches.size(),std::size_t{1});
    CHECK_EQ(scan.stop_error,JournalFormatError::None);
    CHECK_EQ(run.bytes.size(),journal_file_header_size+encoded_batch_size());
    check_batch_identity(scan);
}
TEST_CASE(JOURNAL_WORKER_crash_acked_then_crash_adds_no_bytes){
    TempDir temp;
    const auto no_ack_path=temp.path/"no_ack.journal";
    const auto acked_path=temp.path/"acked.journal";
    const auto no_ack=run_worker_crash(no_ack_path,"durable_published_no_ack");
    const auto acked=run_worker_crash(acked_path,"acked_then_crash");
    check_r1_scan(no_ack.bytes,JournalScanStatus::Clean,1);
    check_r1_scan(acked.bytes,JournalScanStatus::Clean,1);
    const auto no_ack_scan=scan_journal(no_ack.bytes);
    const auto acked_scan=scan_journal(acked.bytes);
    check_header(no_ack_scan);
    check_header(acked_scan);
    CHECK_EQ(no_ack_scan.batches.size(),std::size_t{1});
    CHECK_EQ(acked_scan.batches.size(),std::size_t{1});
    CHECK_EQ(no_ack.bytes.size(),journal_file_header_size+encoded_batch_size());
    CHECK(acked.bytes==no_ack.bytes);
}
TEST_CASE(JOURNAL_WORKER_crash_queued_residue_lost){
    TempDir temp;
    const auto path=temp.path/"queued_residue.journal";
    const auto run=run_worker_crash(path,"queued_residue");
    check_r1_scan(run.bytes,JournalScanStatus::Clean,1);
    const auto scan=scan_journal(run.bytes);
    check_header(scan);
    CHECK_EQ(scan.batches.size(),std::size_t{1});
    CHECK_EQ(scan.stop_error,JournalFormatError::None);
    CHECK_EQ(run.bytes.size(),journal_file_header_size+encoded_batch_size());
    if(!scan.batches.empty())CHECK_EQ(scan.batches.front().batch.value,std::uint64_t{1});
    check_batch_identity(scan);
}
