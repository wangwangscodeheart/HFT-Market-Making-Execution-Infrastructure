#include "test.hpp"
#include "p03/journal_file_sink.hpp"
#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <limits>
#include <memory>
#include <new>
#include <span>
#include <stdexcept>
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
JournalIdentity identity(){return {{"c2b.test.journal"},{1}};}
JournalFileHeader header(){return {{"c2b.test.journal"},{1},journal_max_record_payload,journal_max_batch_bytes};}
JournalBatch batch(std::uint64_t sequence=1,std::uint64_t batch_no=1,std::uint64_t previous=0){
    JournalBatch result;result.writer=identity();result.batch={batch_no};result.previous_last={previous};
    result.records.push_back({JournalRecordType::TxInput,1,{sequence},std::vector<std::byte>(4,std::byte{1})});
    return result;
}
JournalDurabilityAcknowledgement ack(std::uint64_t batch_no=1,std::uint64_t sequence=1){
    return {identity(),{batch_no},{sequence}};
}
std::vector<std::byte> read_all(const std::filesystem::path& path){
    std::ifstream in(path,std::ios::binary|std::ios::ate);
    if(!in)return {};
    const auto size=in.tellg();
    in.seekg(0);
    std::vector<std::byte> bytes(static_cast<std::size_t>(size));
    in.read(reinterpret_cast<char*>(bytes.data()),size);
    return bytes;
}
struct TempDir {
    std::filesystem::path path;
    TempDir(){
        static std::size_t serial{};
        const auto stamp=std::chrono::steady_clock::now().time_since_epoch().count();
        path=std::filesystem::temp_directory_path()/("p03_c2b_"+std::to_string(stamp)+"_"+std::to_string(++serial));
        std::filesystem::create_directory(path);
    }
    ~TempDir(){std::error_code ec;std::filesystem::remove_all(path,ec);}
};
std::filesystem::path executable_directory(){
    std::wstring buffer(32768,L'\0');
    const DWORD length=GetModuleFileNameW(nullptr,buffer.data(),static_cast<DWORD>(buffer.size()));
    if(length==0 || length>=buffer.size())return {};
    buffer.resize(length);
    return std::filesystem::path(buffer).parent_path();
}
std::filesystem::path commit_child_path(){
    return executable_directory()/L"p03_journal_commit_crash_probe.exe";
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
        if(WaitForSingleObject(info.hProcess,0)!=WAIT_OBJECT_0)TerminateProcess(info.hProcess,0xC2D0);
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
ChildRun run_commit_child_scenario(const std::filesystem::path& path,const std::string& scenario){
    ChildRun run;
    const auto child=commit_child_path();
    CHECK(std::filesystem::exists(child));
    const auto phase=path.parent_path()/(path.filename().wstring()+L".phase");
    ChildProcess process;
    const std::wstring command=quote_path(child)+L" "+quote_path(path)+L" "+quote_ascii(scenario)+L" "+quote_path(phase);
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
    CHECK_EQ(run.exit_code,static_cast<DWORD>(0xC2D0));
    return run;
}
struct FailingIo final : detail::JournalFileIo {
    int fake_handle{};
    std::size_t writes{};
    std::size_t flushes{};
    bool fail_after_header_write{};
    bool fail_after_header_sync{};
    bool fail_close{};
    bool throw_close{};
    std::uint32_t write_error{5};
    std::uint32_t sync_error{6};
    detail::JournalIoCreate create_new(const std::filesystem::path&,std::uint32_t& os_error) override {
        os_error=0;
        return {&fake_handle,JournalFileError::None,0};
    }
    bool write(void*,std::span<const std::byte> data,std::size_t& written,std::uint32_t& os_error) override {
        ++writes;
        if(fail_after_header_write && writes>1){written=0;os_error=write_error;return false;}
        written=data.size();
        os_error=0;
        return true;
    }
    bool flush(void*,std::uint32_t& os_error) override {
        ++flushes;
        if(fail_after_header_sync && flushes>1){os_error=sync_error;return false;}
        os_error=0;
        return true;
    }
    bool close(void*,std::uint32_t& os_error) override {
        if(throw_close)throw std::runtime_error("close threw");
        if(fail_close){os_error=8;return false;}
        os_error=0;
        return true;
    }
};
struct StubSyncSink final : JournalSyncSink {
    JournalWriteResult write(std::span<const std::byte> data) override {return {data.size(),0,false};}
    JournalSyncResult sync() override {return {true,0};}
    bool ready() const noexcept override {return true;}
};
struct ScriptedSyncSink final : JournalSyncSink {
    enum class Mode {Success,Fail,Throw,BadAlloc};
    Mode mode{Mode::Success};
    bool ready_state{true};
    std::int32_t error{};
    std::size_t syncs{};
    std::size_t fail_after{std::numeric_limits<std::size_t>::max()};
    std::vector<std::byte> bytes;
    bool ready() const noexcept override {return ready_state;}
    JournalWriteResult write(std::span<const std::byte> data) override {
        if(bytes.size()>=fail_after)return {0,error,true};
        const auto remaining=fail_after-bytes.size();
        const auto count=std::min(data.size(),remaining);
        bytes.insert(bytes.end(),data.begin(),data.begin()+static_cast<std::ptrdiff_t>(count));
        return {count,0,false};
    }
    JournalSyncResult sync() override {
        ++syncs;
        if(mode==Mode::Fail)return {false,error};
        if(mode==Mode::Throw)throw std::runtime_error("sync threw");
        if(mode==Mode::BadAlloc)throw std::bad_alloc();
        return {true,0};
    }
};
struct PlainSink final : JournalSink {
    std::size_t writes{};
    JournalWriteResult write(std::span<const std::byte> data) override {++writes;return {data.size(),0,false};}
};
struct CountingIo final : detail::JournalFileIo {
    HANDLE handle{INVALID_HANDLE_VALUE};
    std::size_t writes{},flushes{},closes{};
    detail::JournalIoCreate create_new(const std::filesystem::path& path,std::uint32_t& os_error) override {
        const HANDLE opened=CreateFileW(path.c_str(),GENERIC_WRITE,0,nullptr,CREATE_NEW,
            FILE_ATTRIBUTE_NORMAL|FILE_FLAG_WRITE_THROUGH,nullptr);
        if(opened==INVALID_HANDLE_VALUE){
            os_error=static_cast<std::uint32_t>(GetLastError());
            return {{},JournalFileError::CreateFailed,os_error};
        }
        handle=opened;
        os_error=0;
        return {opened,JournalFileError::None,0};
    }
    bool write(void*,std::span<const std::byte> data,std::size_t& written,std::uint32_t& os_error) override {
        ++writes;
        DWORD count{};
        if(!WriteFile(handle,data.data(),static_cast<DWORD>(data.size()),&count,nullptr)){
            written=0;
            os_error=static_cast<std::uint32_t>(GetLastError());
            return false;
        }
        written=count;
        os_error=0;
        return true;
    }
    bool flush(void*,std::uint32_t& os_error) override {
        ++flushes;
        if(!FlushFileBuffers(handle)){
            os_error=static_cast<std::uint32_t>(GetLastError());
            return false;
        }
        os_error=0;
        return true;
    }
    bool close(void*,std::uint32_t& os_error) override {
        ++closes;
        if(handle==INVALID_HANDLE_VALUE){os_error=0;return true;}
        const bool ok=CloseHandle(handle)!=FALSE;
        os_error=ok?0:static_cast<std::uint32_t>(GetLastError());
        handle=INVALID_HANDLE_VALUE;
        return ok;
    }
};
}
TEST_CASE(JOURNAL_FILE_SINK_requires_ready_file){
    JournalFile invalid;
    CHECK_THROWS(JournalFileSink(invalid),std::invalid_argument);
}
TEST_CASE(JOURNAL_FILE_SINK_writes_batch_and_syncs_real_file){
    TempDir temp;
    const auto path=temp.path/"commit.journal";
    const auto source=header();
    auto created=JournalFile::create_new(path,source);
    CHECK_EQ(created.result.error,JournalFileError::None);
    CHECK(created.file->ready());
    JournalFileSink sink(*created.file);
    const auto encoded=encode_journal_batch(batch(),source);
    CHECK_EQ(encoded.error,JournalFormatError::None);
    const auto written=sink.write(encoded.bytes);
    CHECK(!written.failed);
    CHECK_EQ(written.written,encoded.bytes.size());
    const auto synced=sink.sync();
    CHECK(synced.synced);
    CHECK_EQ(created.file->close().error,JournalFileError::None);
    const auto bytes=read_all(path);
    CHECK_EQ(bytes.size(),journal_file_header_size+encoded.bytes.size());
    CHECK(std::equal(encoded.bytes.begin(),encoded.bytes.end(),bytes.begin()+static_cast<std::ptrdiff_t>(journal_file_header_size)));
    const auto decoded=decode_journal_batch(std::span<const std::byte>(bytes).subspan(journal_file_header_size),source);
    CHECK_EQ(decoded.error,JournalFormatError::None);
    CHECK_EQ(decoded.boundary.last.value,1U);
}
TEST_CASE(JOURNAL_FILE_SINK_maps_write_failure){
    auto io=std::make_shared<FailingIo>();io->fail_after_header_write=true;
    JournalFileOptions options;options.io=io;
    auto created=JournalFile::create_new("fake.journal",header(),options);
    CHECK(created.file->ready());
    JournalFileSink sink(*created.file);
    const std::vector<std::byte> data{std::byte{1}};
    const auto result=sink.write(data);
    CHECK(result.failed);
    CHECK_EQ(result.error,5);
}
TEST_CASE(JOURNAL_FILE_SINK_maps_sync_failure){
    auto io=std::make_shared<FailingIo>();io->fail_after_header_sync=true;
    JournalFileOptions options;options.io=io;
    auto created=JournalFile::create_new("fake.journal",header(),options);
    CHECK(created.file->ready());
    JournalFileSink sink(*created.file);
    const auto result=sink.sync();
    CHECK(!result.synced);
    CHECK_EQ(result.io_error,6);
}
TEST_CASE(JOURNAL_FILE_SINK_sync_after_close_fails){
    TempDir temp;
    const auto path=temp.path/"closed.journal";
    auto created=JournalFile::create_new(path,header());
    CHECK(created.file->ready());
    JournalFileSink sink(*created.file);
    CHECK_EQ(created.file->close().error,JournalFileError::None);
    CHECK(!sink.sync().synced);
}
TEST_CASE(JOURNAL_FILE_SINK_write_after_close_fails){
    TempDir temp;
    const auto path=temp.path/"closed-write.journal";
    auto created=JournalFile::create_new(path,header());
    CHECK(created.file->ready());
    JournalFileSink sink(*created.file);
    CHECK_EQ(created.file->close().error,JournalFileError::None);
    const std::vector<std::byte> data{std::byte{1}};
    CHECK(sink.write(data).failed);
}
TEST_CASE(JOURNAL_FILE_SINK_write_and_sync_after_close_failure_are_rejected){
    auto io=std::make_shared<FailingIo>();io->fail_close=true;
    JournalFileOptions options;options.io=io;
    auto created=JournalFile::create_new("fake.journal",header(),options);
    CHECK(created.file->ready());
    JournalFileSink sink(*created.file);
    CHECK_EQ(created.file->close().error,JournalFileError::CloseFailed);
    CHECK_EQ(created.file->state(),JournalFileState::CloseFailed);
    const std::vector<std::byte> data{std::byte{1}};
    CHECK(sink.write(data).failed);
    CHECK(!sink.sync().synced);
}
TEST_CASE(JOURNAL_FILE_SINK_write_and_sync_after_close_unknown_are_rejected){
    auto io=std::make_shared<FailingIo>();io->throw_close=true;
    JournalFileOptions options;options.io=io;
    auto created=JournalFile::create_new("fake.journal",header(),options);
    CHECK(created.file->ready());
    JournalFileSink sink(*created.file);
    CHECK_EQ(created.file->close().error,JournalFileError::CloseUnknown);
    CHECK_EQ(created.file->state(),JournalFileState::CloseUnknown);
    const std::vector<std::byte> data{std::byte{1}};
    CHECK(sink.write(data).failed);
    CHECK(!sink.sync().synced);
}
TEST_CASE(JOURNAL_WRITER_sync_sink_constructor_accepts_matching_epoch){
    StubSyncSink sink;
    JournalWriter writer(sink,{identity(),3,header()});
    CHECK_EQ(writer.snapshot().state,JournalWriterState::Healthy);
}
TEST_CASE(JOURNAL_WRITER_durable_starts_at_zero_and_append_does_not_advance){
    ScriptedSyncSink sink;
    JournalWriter writer(sink,{identity(),3,header()});
    auto snapshot=writer.snapshot();
    CHECK_EQ(snapshot.durable_sequence,0U);
    CHECK(!snapshot.last_durable);
    const auto result=writer.append(batch());
    CHECK_EQ(result.error,JournalAppendError::None);
    snapshot=writer.snapshot();
    CHECK_EQ(snapshot.written_sequence,1U);
    CHECK_EQ(snapshot.durable_sequence,0U);
    CHECK(!snapshot.last_durable);
    CHECK_EQ(sink.syncs,0U);
}
TEST_CASE(JOURNAL_WRITER_sync_durable_advances_after_success){
    ScriptedSyncSink sink;
    JournalWriter writer(sink,{identity(),3,header()});
    CHECK_EQ(writer.append(batch()).error,JournalAppendError::None);
    const auto result=writer.sync_durable();
    CHECK_EQ(result.error,JournalSyncError::None);
    CHECK(result.synced);
    CHECK_EQ(result.durable_sequence,1U);
    const auto snapshot=writer.snapshot();
    CHECK_EQ(snapshot.state,JournalWriterState::Healthy);
    CHECK_EQ(snapshot.durable_sequence,1U);
    CHECK(snapshot.last_durable);
    CHECK_EQ(snapshot.last_durable->last.value,1U);
    CHECK_EQ(sink.syncs,1U);
}
TEST_CASE(JOURNAL_WRITER_group_commit_advances_to_last_written){
    ScriptedSyncSink sink;
    JournalWriter writer(sink,{identity(),3,header()});
    CHECK_EQ(writer.append(batch(1,1,0)).error,JournalAppendError::None);
    CHECK_EQ(writer.append(batch(2,2,1)).error,JournalAppendError::None);
    CHECK_EQ(writer.append(batch(3,3,2)).error,JournalAppendError::None);
    CHECK_EQ(writer.snapshot().durable_sequence,0U);
    const auto result=writer.sync_durable();
    CHECK_EQ(result.error,JournalSyncError::None);
    CHECK(result.synced);
    CHECK_EQ(result.durable_sequence,3U);
    const auto snapshot=writer.snapshot();
    CHECK_EQ(snapshot.durable_sequence,3U);
    CHECK(snapshot.last_durable);
    CHECK_EQ(snapshot.last_durable->batch.value,3U);
    CHECK_EQ(sink.syncs,1U);
}
TEST_CASE(JOURNAL_WRITER_empty_and_repeated_sync_are_noops){
    ScriptedSyncSink sink;
    JournalWriter writer(sink,{identity(),3,header()});
    const auto empty=writer.sync_durable();
    CHECK_EQ(empty.error,JournalSyncError::None);
    CHECK(!empty.synced);
    CHECK_EQ(sink.syncs,0U);
    CHECK_EQ(writer.append(batch()).error,JournalAppendError::None);
    CHECK_EQ(writer.sync_durable().error,JournalSyncError::None);
    CHECK_EQ(sink.syncs,1U);
    const auto repeated=writer.sync_durable();
    CHECK_EQ(repeated.error,JournalSyncError::None);
    CHECK(!repeated.synced);
    CHECK_EQ(repeated.durable_sequence,1U);
    CHECK_EQ(sink.syncs,1U);
}
TEST_CASE(JOURNAL_WRITER_plain_sink_sync_is_unsupported){
    PlainSink sink;
    JournalWriter writer(sink,{identity(),3,header()});
    CHECK_EQ(writer.append(batch()).error,JournalAppendError::None);
    const auto result=writer.sync_durable();
    CHECK_EQ(result.error,JournalSyncError::Unsupported);
    CHECK(!result.synced);
    CHECK_EQ(result.durable_sequence,0U);
    CHECK_EQ(writer.snapshot().state,JournalWriterState::Healthy);
    CHECK_EQ(writer.snapshot().written_sequence,1U);
}
TEST_CASE(JOURNAL_WRITER_sync_failure_poisons_and_freezes_durable){
    ScriptedSyncSink sink;
    JournalWriter writer(sink,{identity(),3,header()});
    CHECK_EQ(writer.append(batch(1,1,0)).error,JournalAppendError::None);
    CHECK_EQ(writer.sync_durable().error,JournalSyncError::None);
    CHECK_EQ(writer.append(batch(2,2,1)).error,JournalAppendError::None);
    sink.mode=ScriptedSyncSink::Mode::Fail;
    sink.error=7;
    const auto failed=writer.sync_durable();
    CHECK_EQ(failed.error,JournalSyncError::SyncFailed);
    CHECK_EQ(failed.state,JournalWriterState::Poisoned);
    CHECK_EQ(failed.durable_sequence,1U);
    CHECK_EQ(failed.written_sequence,2U);
    const auto snapshot=writer.snapshot();
    CHECK_EQ(snapshot.durable_sequence,1U);
    CHECK(snapshot.fault);
    CHECK_EQ(snapshot.fault->error,JournalAppendError::SyncFailed);
    CHECK_EQ(sink.syncs,2U);
    CHECK_EQ(writer.append(batch(3,3,2)).error,JournalAppendError::Poisoned);
    CHECK_EQ(writer.sync_durable().error,JournalSyncError::Poisoned);
    CHECK_EQ(sink.syncs,2U);
}
TEST_CASE(JOURNAL_WRITER_sync_throw_poisons_without_durable){
    ScriptedSyncSink sink;
    JournalWriter writer(sink,{identity(),3,header()});
    CHECK_EQ(writer.append(batch()).error,JournalAppendError::None);
    sink.mode=ScriptedSyncSink::Mode::Throw;
    const auto result=writer.sync_durable();
    CHECK_EQ(result.error,JournalSyncError::SinkException);
    CHECK_EQ(result.state,JournalWriterState::Poisoned);
    CHECK_EQ(result.durable_sequence,0U);
    CHECK_EQ(result.written_sequence,1U);
    CHECK(writer.snapshot().fault);
    CHECK_EQ(writer.snapshot().fault->error,JournalAppendError::SinkException);
    CHECK_EQ(sink.syncs,1U);
    CHECK_EQ(writer.sync_durable().error,JournalSyncError::Poisoned);
    CHECK_EQ(sink.syncs,1U);
}
TEST_CASE(JOURNAL_WRITER_sync_bad_alloc_poisons_without_durable){
    ScriptedSyncSink sink;
    JournalWriter writer(sink,{identity(),3,header()});
    CHECK_EQ(writer.append(batch()).error,JournalAppendError::None);
    sink.mode=ScriptedSyncSink::Mode::BadAlloc;
    const auto result=writer.sync_durable();
    CHECK_EQ(result.error,JournalSyncError::AllocationFailure);
    CHECK_EQ(result.state,JournalWriterState::Poisoned);
    CHECK_EQ(result.durable_sequence,0U);
    CHECK_EQ(result.written_sequence,1U);
}
TEST_CASE(JOURNAL_WRITER_partial_write_does_not_advance_written_or_durable){
    ScriptedSyncSink sink;
    sink.fail_after=journal_batch_header_size+5;
    JournalWriter writer(sink,{identity(),3,header()});
    const auto result=writer.append(batch());
    CHECK_EQ(result.error,JournalAppendError::WriteFailed);
    CHECK_EQ(result.produced_sequence,1U);
    CHECK_EQ(result.written_sequence,0U);
    CHECK_EQ(writer.snapshot().state,JournalWriterState::Poisoned);
    CHECK_EQ(writer.snapshot().durable_sequence,0U);
    CHECK(!writer.snapshot().last_durable);
    CHECK_EQ(writer.sync_durable().error,JournalSyncError::Poisoned);
    CHECK_EQ(sink.syncs,0U);
}
TEST_CASE(JOURNAL_WRITER_partial_trailer_does_not_advance_written_or_durable){
    const auto encoded=encode_journal_batch(batch(),header());
    ScriptedSyncSink sink;
    sink.fail_after=encoded.bytes.size()-1;
    JournalWriter writer(sink,{identity(),3,header()});
    const auto result=writer.append(batch());
    CHECK_EQ(result.error,JournalAppendError::WriteFailed);
    CHECK_EQ(result.produced_sequence,1U);
    CHECK_EQ(result.written_sequence,0U);
    const auto snapshot=writer.snapshot();
    CHECK_EQ(snapshot.state,JournalWriterState::Poisoned);
    CHECK_EQ(snapshot.written_sequence,0U);
    CHECK_EQ(snapshot.durable_sequence,0U);
    CHECK(!snapshot.last_durable);
    CHECK_EQ(writer.sync_durable().error,JournalSyncError::Poisoned);
    CHECK_EQ(sink.syncs,0U);
}
TEST_CASE(JOURNAL_WRITER_real_file_sink_sync_advances_durable){
    TempDir temp;
    const auto path=temp.path/"durable.journal";
    const auto source=header();
    auto created=JournalFile::create_new(path,source);
    CHECK_EQ(created.result.error,JournalFileError::None);
    CHECK(created.file->ready());
    JournalFileSink sink(*created.file);
    JournalWriter writer(sink,{identity(),3,source});
    CHECK_EQ(writer.append(batch(1,1,0)).error,JournalAppendError::None);
    const auto first=writer.sync_durable();
    CHECK_EQ(first.error,JournalSyncError::None);
    CHECK(first.synced);
    CHECK_EQ(first.durable_sequence,1U);
    CHECK_EQ(writer.append(batch(2,2,1)).error,JournalAppendError::None);
    const auto second=writer.sync_durable();
    CHECK_EQ(second.error,JournalSyncError::None);
    CHECK(second.synced);
    CHECK_EQ(second.durable_sequence,2U);
    CHECK_EQ(created.file->close().error,JournalFileError::None);
    const auto bytes=read_all(path);
    std::size_t offset=journal_file_header_size;
    const std::span<const std::byte> view(bytes);
    const auto decoded1=decode_journal_batch(view.subspan(offset),source);
    CHECK_EQ(decoded1.error,JournalFormatError::None);
    offset+=decoded1.consumed;
    const auto decoded2=decode_journal_batch(view.subspan(offset),source);
    CHECK_EQ(decoded2.error,JournalFormatError::None);
    CHECK_EQ(decoded2.boundary.last.value,2U);
    offset+=decoded2.consumed;
    CHECK_EQ(offset,bytes.size());
}
TEST_CASE(JOURNAL_WRITER_real_file_batches_readable_before_sync_but_not_durable){
    TempDir temp;
    const auto path=temp.path/"pre-sync.journal";
    const auto source=header();
    auto created=JournalFile::create_new(path,source);
    CHECK(created.file->ready());
    JournalFileSink sink(*created.file);
    JournalWriter writer(sink,{identity(),3,source});
    CHECK_EQ(writer.append(batch(1,1,0)).error,JournalAppendError::None);
    CHECK_EQ(writer.append(batch(2,2,1)).error,JournalAppendError::None);
    CHECK_EQ(writer.snapshot().durable_sequence,0U);
    CHECK_EQ(created.file->close().error,JournalFileError::None);
    CHECK_EQ(writer.snapshot().durable_sequence,0U);
    const auto bytes=read_all(path);
    const std::span<const std::byte> view(bytes);
    const auto decoded1=decode_journal_batch(view.subspan(journal_file_header_size),source);
    CHECK_EQ(decoded1.error,JournalFormatError::None);
    const auto offset=journal_file_header_size+decoded1.consumed;
    const auto decoded2=decode_journal_batch(view.subspan(offset),source);
    CHECK_EQ(decoded2.error,JournalFormatError::None);
    CHECK_EQ(decoded2.boundary.last.value,2U);
    CHECK_EQ(offset+decoded2.consumed,bytes.size());
}
TEST_CASE(JOURNAL_WRITER_sync_after_file_close_poisons){
    TempDir temp;
    const auto path=temp.path/"sync-closed.journal";
    const auto source=header();
    auto created=JournalFile::create_new(path,source);
    CHECK(created.file->ready());
    JournalFileSink sink(*created.file);
    JournalWriter writer(sink,{identity(),3,source});
    CHECK_EQ(writer.append(batch()).error,JournalAppendError::None);
    CHECK_EQ(created.file->close().error,JournalFileError::None);
    const auto result=writer.sync_durable();
    CHECK_EQ(result.error,JournalSyncError::NotReady);
    CHECK_EQ(result.state,JournalWriterState::Poisoned);
    CHECK_EQ(result.written_sequence,1U);
    CHECK_EQ(result.durable_sequence,0U);
}
TEST_CASE(JOURNAL_WRITER_sync_noop_after_file_close_is_rejected){
    TempDir temp;
    const auto path=temp.path/"sync-noop-closed.journal";
    const auto source=header();
    auto created=JournalFile::create_new(path,source);
    CHECK(created.file->ready());
    JournalFileSink sink(*created.file);
    JournalWriter writer(sink,{identity(),3,source});
    CHECK_EQ(writer.append(batch()).error,JournalAppendError::None);
    const auto synced=writer.sync_durable();
    CHECK_EQ(synced.error,JournalSyncError::None);
    CHECK(synced.synced);
    CHECK_EQ(writer.snapshot().durable_sequence,writer.snapshot().written_sequence);
    CHECK_EQ(created.file->close().error,JournalFileError::None);
    const auto result=writer.sync_durable();
    CHECK_EQ(result.error,JournalSyncError::NotReady);
    CHECK(!result.synced);
    CHECK_EQ(result.durable_sequence,1U);
    CHECK_EQ(result.written_sequence,1U);
    CHECK_EQ(writer.snapshot().state,JournalWriterState::Poisoned);
    CHECK(writer.snapshot().last_durable);
}
TEST_CASE(JOURNAL_WRITER_sync_noop_with_unready_sink_does_not_call_sync){
    ScriptedSyncSink sink;
    JournalWriter writer(sink,{identity(),3,header()});
    CHECK_EQ(writer.append(batch()).error,JournalAppendError::None);
    CHECK_EQ(writer.sync_durable().error,JournalSyncError::None);
    CHECK_EQ(sink.syncs,1U);
    sink.ready_state=false;
    const auto result=writer.sync_durable();
    CHECK_EQ(result.error,JournalSyncError::NotReady);
    CHECK(!result.synced);
    CHECK_EQ(result.durable_sequence,1U);
    CHECK_EQ(sink.syncs,1U);
    CHECK_EQ(writer.snapshot().state,JournalWriterState::Poisoned);
}
TEST_CASE(JOURNAL_WRITER_ack_starts_zero_and_sync_does_not_auto_ack){
    ScriptedSyncSink sink;
    JournalWriter writer(sink,{identity(),3,header()});
    auto snapshot=writer.snapshot();
    CHECK_EQ(snapshot.acknowledged_sequence,0U);
    CHECK(!snapshot.last_acknowledged);
    CHECK_EQ(writer.append(batch()).error,JournalAppendError::None);
    CHECK_EQ(writer.acknowledge(ack()).status,JournalAckStatus::NotDurable);
    CHECK_EQ(writer.snapshot().acknowledged_sequence,0U);
    CHECK_EQ(writer.sync_durable().error,JournalSyncError::None);
    snapshot=writer.snapshot();
    CHECK_EQ(snapshot.durable_sequence,1U);
    CHECK_EQ(snapshot.acknowledged_sequence,0U);
    CHECK(!snapshot.last_acknowledged);
}
TEST_CASE(JOURNAL_WRITER_ack_latest_durable_and_duplicate){
    ScriptedSyncSink sink;
    JournalWriter writer(sink,{identity(),3,header()});
    CHECK_EQ(writer.append(batch()).error,JournalAppendError::None);
    CHECK_EQ(writer.sync_durable().error,JournalSyncError::None);
    const auto accepted=writer.acknowledge(ack());
    CHECK_EQ(accepted.status,JournalAckStatus::Accepted);
    CHECK_EQ(accepted.acknowledged_sequence,1U);
    auto snapshot=writer.snapshot();
    CHECK_EQ(snapshot.acknowledged_sequence,1U);
    CHECK(snapshot.last_acknowledged);
    CHECK_EQ(snapshot.last_acknowledged->batch.value,1U);
    CHECK_EQ(snapshot.last_acknowledged->last.value,1U);
    CHECK_EQ(sink.syncs,1U);
    const auto bytes=sink.bytes.size();
    const auto duplicate=writer.acknowledge(ack());
    CHECK_EQ(duplicate.status,JournalAckStatus::Duplicate);
    CHECK_EQ(duplicate.acknowledged_sequence,1U);
    CHECK_EQ(sink.syncs,1U);
    CHECK_EQ(sink.bytes.size(),bytes);
    CHECK_EQ(writer.snapshot().state,JournalWriterState::Healthy);
}
TEST_CASE(JOURNAL_WRITER_ack_wrong_identity_and_epoch_rejected_before_stale){
    ScriptedSyncSink sink;
    JournalWriter writer(sink,{identity(),3,header()});
    CHECK_EQ(writer.append(batch(1,1,0)).error,JournalAppendError::None);
    CHECK_EQ(writer.append(batch(2,2,1)).error,JournalAppendError::None);
    CHECK_EQ(writer.sync_durable().error,JournalSyncError::None);
    JournalDurabilityAcknowledgement wrong_journal{};
    wrong_journal.writer={{"other.journal"},{1}};
    wrong_journal.batch={1};
    wrong_journal.durable_seq={1};
    CHECK_EQ(writer.acknowledge(wrong_journal).status,JournalAckStatus::WrongIdentity);
    JournalDurabilityAcknowledgement wrong_epoch{};
    wrong_epoch.writer={{"c2b.test.journal"},{2}};
    wrong_epoch.batch={1};
    wrong_epoch.durable_seq={1};
    CHECK_EQ(writer.acknowledge(wrong_epoch).status,JournalAckStatus::WrongEpoch);
    CHECK_EQ(writer.snapshot().acknowledged_sequence,0U);
    CHECK_EQ(writer.snapshot().state,JournalWriterState::Healthy);
    CHECK_EQ(sink.syncs,1U);
}
TEST_CASE(JOURNAL_WRITER_ack_future_and_invalid_boundaries_rejected){
    ScriptedSyncSink sink;
    JournalWriter writer(sink,{identity(),3,header()});
    CHECK_EQ(writer.append(batch()).error,JournalAppendError::None);
    CHECK_EQ(writer.sync_durable().error,JournalSyncError::None);
    const auto before=writer.snapshot();
    const auto bytes=sink.bytes.size();
    const auto syncs=sink.syncs;
    CHECK_EQ(writer.acknowledge(ack(2,2)).status,JournalAckStatus::FutureBoundary);
    CHECK_EQ(writer.acknowledge(ack(1,2)).status,JournalAckStatus::FutureBoundary);
    CHECK_EQ(writer.acknowledge(ack(0,1)).status,JournalAckStatus::InvalidBoundary);
    CHECK_EQ(writer.acknowledge(ack(1,0)).status,JournalAckStatus::InvalidBoundary);
    const auto after=writer.snapshot();
    CHECK_EQ(after.state,JournalWriterState::Healthy);
    CHECK_EQ(after.acknowledged_sequence,0U);
    CHECK_EQ(after.durable_sequence,1U);
    CHECK_EQ(after.produced_sequence,before.produced_sequence);
    CHECK_EQ(after.written_sequence,before.written_sequence);
    CHECK_EQ(sink.syncs,syncs);
    CHECK_EQ(sink.bytes.size(),bytes);
}
TEST_CASE(JOURNAL_WRITER_ack_written_but_not_durable_rejected){
    ScriptedSyncSink sink;
    JournalWriter writer(sink,{identity(),3,header()});
    CHECK_EQ(writer.append(batch(1,1,0)).error,JournalAppendError::None);
    CHECK_EQ(writer.sync_durable().error,JournalSyncError::None);
    CHECK_EQ(writer.append(batch(2,2,1)).error,JournalAppendError::None);
    CHECK_EQ(writer.acknowledge(ack(2,2)).status,JournalAckStatus::FutureBoundary);
    CHECK_EQ(writer.snapshot().acknowledged_sequence,0U);
    CHECK_EQ(writer.snapshot().durable_sequence,1U);
    CHECK_EQ(writer.snapshot().written_sequence,2U);
    CHECK_EQ(writer.snapshot().state,JournalWriterState::Healthy);
    CHECK_EQ(sink.syncs,1U);
}
TEST_CASE(JOURNAL_WRITER_ack_does_not_touch_sink_or_other_prefixes){
    ScriptedSyncSink sink;
    JournalWriter writer(sink,{identity(),3,header()});
    CHECK_EQ(writer.append(batch()).error,JournalAppendError::None);
    CHECK_EQ(writer.sync_durable().error,JournalSyncError::None);
    const auto before=writer.snapshot();
    const auto bytes=sink.bytes.size();
    const auto syncs=sink.syncs;
    CHECK_EQ(writer.acknowledge(ack()).status,JournalAckStatus::Accepted);
    const auto after=writer.snapshot();
    CHECK_EQ(sink.bytes.size(),bytes);
    CHECK_EQ(sink.syncs,syncs);
    CHECK_EQ(after.produced_sequence,before.produced_sequence);
    CHECK_EQ(after.written_sequence,before.written_sequence);
    CHECK_EQ(after.durable_sequence,before.durable_sequence);
    CHECK_EQ(after.acknowledged_sequence,1U);
    CHECK_EQ(after.state,JournalWriterState::Healthy);
}
TEST_CASE(JOURNAL_WRITER_ack_group_commit_latest_then_middle_stale_duplicate){
    ScriptedSyncSink sink;
    JournalWriter writer(sink,{identity(),3,header()});
    CHECK_EQ(writer.append(batch(1,1,0)).error,JournalAppendError::None);
    CHECK_EQ(writer.append(batch(2,2,1)).error,JournalAppendError::None);
    CHECK_EQ(writer.append(batch(3,3,2)).error,JournalAppendError::None);
    CHECK_EQ(writer.acknowledge(ack(3,3)).status,JournalAckStatus::NotDurable);
    CHECK_EQ(writer.sync_durable().error,JournalSyncError::None);
    const auto accepted=writer.acknowledge(ack(3,3));
    CHECK_EQ(accepted.status,JournalAckStatus::Accepted);
    CHECK_EQ(accepted.acknowledged_sequence,3U);
    const auto stale=writer.acknowledge(ack(2,2));
    CHECK_EQ(stale.status,JournalAckStatus::Stale);
    CHECK_EQ(stale.acknowledged_sequence,3U);
    const auto duplicate=writer.acknowledge(ack(3,3));
    CHECK_EQ(duplicate.status,JournalAckStatus::Duplicate);
    CHECK_EQ(duplicate.acknowledged_sequence,3U);
    const auto snapshot=writer.snapshot();
    CHECK_EQ(snapshot.produced_sequence,3U);
    CHECK_EQ(snapshot.written_sequence,3U);
    CHECK_EQ(snapshot.durable_sequence,3U);
    CHECK_EQ(snapshot.acknowledged_sequence,3U);
    CHECK_EQ(snapshot.state,JournalWriterState::Healthy);
    CHECK_EQ(sink.syncs,1U);
}
TEST_CASE(JOURNAL_WRITER_ack_after_append_failure_accepts_only_durable){
    ScriptedSyncSink sink;
    JournalWriter writer(sink,{identity(),3,header()});
    CHECK_EQ(writer.append(batch(1,1,0)).error,JournalAppendError::None);
    CHECK_EQ(writer.sync_durable().error,JournalSyncError::None);
    sink.fail_after=sink.bytes.size()+journal_batch_header_size+5;
    CHECK_EQ(writer.append(batch(2,2,1)).error,JournalAppendError::WriteFailed);
    CHECK_EQ(writer.snapshot().state,JournalWriterState::Poisoned);
    CHECK_EQ(writer.snapshot().written_sequence,1U);
    CHECK_EQ(writer.snapshot().durable_sequence,1U);
    const auto accepted=writer.acknowledge(ack(1,1));
    CHECK_EQ(accepted.status,JournalAckStatus::Accepted);
    CHECK_EQ(accepted.acknowledged_sequence,1U);
    CHECK_EQ(writer.snapshot().state,JournalWriterState::Poisoned);
    CHECK_EQ(writer.acknowledge(ack(2,2)).status,JournalAckStatus::FutureBoundary);
    CHECK_EQ(writer.snapshot().acknowledged_sequence,1U);
    CHECK_EQ(writer.append(batch(3,3,2)).error,JournalAppendError::Poisoned);
    CHECK_EQ(writer.sync_durable().error,JournalSyncError::Poisoned);
    CHECK_EQ(sink.syncs,1U);
}
TEST_CASE(JOURNAL_WRITER_ack_after_sync_failure_accepts_only_frozen_durable){
    ScriptedSyncSink sink;
    JournalWriter writer(sink,{identity(),3,header()});
    CHECK_EQ(writer.append(batch(1,1,0)).error,JournalAppendError::None);
    CHECK_EQ(writer.sync_durable().error,JournalSyncError::None);
    CHECK_EQ(writer.append(batch(2,2,1)).error,JournalAppendError::None);
    sink.mode=ScriptedSyncSink::Mode::Fail;
    CHECK_EQ(writer.sync_durable().error,JournalSyncError::SyncFailed);
    CHECK_EQ(writer.snapshot().state,JournalWriterState::Poisoned);
    CHECK_EQ(writer.snapshot().durable_sequence,1U);
    CHECK_EQ(writer.snapshot().written_sequence,2U);
    const auto accepted=writer.acknowledge(ack(1,1));
    CHECK_EQ(accepted.status,JournalAckStatus::Accepted);
    CHECK_EQ(accepted.acknowledged_sequence,1U);
    CHECK_EQ(writer.snapshot().state,JournalWriterState::Poisoned);
    CHECK_EQ(writer.acknowledge(ack(2,2)).status,JournalAckStatus::FutureBoundary);
    CHECK_EQ(writer.snapshot().acknowledged_sequence,1U);
    CHECK_EQ(writer.sync_durable().error,JournalSyncError::Poisoned);
    CHECK_EQ(sink.syncs,2U);
}
TEST_CASE(JOURNAL_WRITER_ack_wrong_identity_or_epoch_older_boundary_rejected){
    ScriptedSyncSink sink;
    JournalWriter writer(sink,{identity(),3,header()});
    CHECK_EQ(writer.append(batch(1,1,0)).error,JournalAppendError::None);
    CHECK_EQ(writer.append(batch(2,2,1)).error,JournalAppendError::None);
    CHECK_EQ(writer.append(batch(3,3,2)).error,JournalAppendError::None);
    CHECK_EQ(writer.sync_durable().error,JournalSyncError::None);
    CHECK_EQ(writer.acknowledge(ack(3,3)).status,JournalAckStatus::Accepted);
    JournalDurabilityAcknowledgement wrong_journal{};
    wrong_journal.writer={{"other.journal"},{1}};
    wrong_journal.batch={2};
    wrong_journal.durable_seq={2};
    CHECK_EQ(writer.acknowledge(wrong_journal).status,JournalAckStatus::WrongIdentity);
    JournalDurabilityAcknowledgement wrong_epoch{};
    wrong_epoch.writer={{"c2b.test.journal"},{2}};
    wrong_epoch.batch={2};
    wrong_epoch.durable_seq={2};
    CHECK_EQ(writer.acknowledge(wrong_epoch).status,JournalAckStatus::WrongEpoch);
    CHECK_EQ(writer.snapshot().acknowledged_sequence,3U);
}
TEST_CASE(JOURNAL_WRITER_ack_real_file_does_no_io){
    TempDir temp;
    const auto path=temp.path/"ack-zero-io.journal";
    const auto source=header();
    auto io=std::make_shared<CountingIo>();
    JournalFileOptions options;options.io=io;
    auto created=JournalFile::create_new(path,source,options);
    CHECK_EQ(created.result.error,JournalFileError::None);
    CHECK(created.file->ready());
    JournalFileSink sink(*created.file);
    JournalWriter writer(sink,{identity(),3,source});
    CHECK_EQ(writer.append(batch()).error,JournalAppendError::None);
    CHECK_EQ(writer.sync_durable().error,JournalSyncError::None);
    io->writes=0;
    io->flushes=0;
    const auto accepted=writer.acknowledge(ack());
    CHECK_EQ(accepted.status,JournalAckStatus::Accepted);
    CHECK_EQ(accepted.acknowledged_sequence,1U);
    CHECK_EQ(io->writes,0U);
    CHECK_EQ(io->flushes,0U);
    CHECK(created.file->ready());
    CHECK_EQ(writer.snapshot().state,JournalWriterState::Healthy);
    CHECK_EQ(created.file->close().error,JournalFileError::None);
    const auto bytes=read_all(path);
    const auto expected=encode_journal_batch(batch(),source);
    CHECK_EQ(bytes.size(),journal_file_header_size+expected.bytes.size());
    CHECK(std::equal(expected.bytes.begin(),expected.bytes.end(),
        bytes.begin()+static_cast<std::ptrdiff_t>(journal_file_header_size)));
}
TEST_CASE(JOURNAL_C2D_D1_exit_after_header_before_batch){
    TempDir temp;
    const auto path=temp.path/"d1.journal";
    const auto run=run_commit_child_scenario(path,"header_ready");
    CHECK(run.completed);
    if(!run.completed)return;
    CHECK_EQ(run.bytes.size(),journal_file_header_size);
    const auto decoded=decode_journal_file_header(std::span<const std::byte>(run.bytes));
    CHECK_EQ(decoded.error,JournalFormatError::None);
    CHECK_EQ(decoded.header.journal.value,header().journal.value);
    auto next=JournalFile::create_new(path,header());
    CHECK_EQ(next.result.error,JournalFileError::FileAlreadyExists);
    CHECK(read_all(path)==run.bytes);
}
TEST_CASE(JOURNAL_C2D_D2_exit_after_partial_record){
    TempDir temp;
    const auto path=temp.path/"d2.journal";
    const auto encoded=encode_journal_batch(batch(),header());
    const auto limit=journal_batch_header_size+5;
    const auto run=run_commit_child_scenario(path,"partial_record");
    CHECK(run.completed);
    if(!run.completed)return;
    CHECK_EQ(run.bytes.size(),journal_file_header_size+limit);
    const auto bytes=std::span<const std::byte>(run.bytes);
    CHECK_EQ(decode_journal_file_header(bytes.first(journal_file_header_size)).error,JournalFormatError::None);
    CHECK(std::equal(bytes.begin()+static_cast<std::ptrdiff_t>(journal_file_header_size),bytes.end(),encoded.bytes.begin()));
    CHECK_EQ(decode_journal_batch(bytes.subspan(journal_file_header_size),header()).error,JournalFormatError::Truncated);
    auto next=JournalFile::create_new(path,header());
    CHECK_EQ(next.result.error,JournalFileError::FileAlreadyExists);
    CHECK(read_all(path)==run.bytes);
}
TEST_CASE(JOURNAL_C2D_D3_exit_after_partial_trailer){
    TempDir temp;
    const auto path=temp.path/"d3.journal";
    const auto encoded=encode_journal_batch(batch(),header());
    const auto limit=encoded.bytes.size()-journal_batch_trailer_size+10;
    const auto run=run_commit_child_scenario(path,"partial_trailer");
    CHECK(run.completed);
    if(!run.completed)return;
    CHECK_EQ(run.bytes.size(),journal_file_header_size+limit);
    const auto bytes=std::span<const std::byte>(run.bytes);
    CHECK_EQ(decode_journal_file_header(bytes.first(journal_file_header_size)).error,JournalFormatError::None);
    CHECK(std::equal(bytes.begin()+static_cast<std::ptrdiff_t>(journal_file_header_size),bytes.end(),encoded.bytes.begin()));
    CHECK_EQ(decode_journal_batch(bytes.subspan(journal_file_header_size),header()).error,JournalFormatError::Truncated);
    auto next=JournalFile::create_new(path,header());
    CHECK_EQ(next.result.error,JournalFileError::FileAlreadyExists);
    CHECK(read_all(path)==run.bytes);
}
TEST_CASE(JOURNAL_C2D_D4_exit_after_full_batch_before_sync){
    TempDir temp;
    const auto path=temp.path/"d4.journal";
    const auto encoded=encode_journal_batch(batch(),header());
    const auto run=run_commit_child_scenario(path,"batch_written");
    CHECK(run.completed);
    if(!run.completed)return;
    CHECK_EQ(run.bytes.size(),journal_file_header_size+encoded.bytes.size());
    const auto bytes=std::span<const std::byte>(run.bytes);
    CHECK_EQ(decode_journal_file_header(bytes.first(journal_file_header_size)).error,JournalFormatError::None);
    const auto decoded=decode_journal_batch(bytes.subspan(journal_file_header_size),header());
    CHECK_EQ(decoded.error,JournalFormatError::None);
    CHECK_EQ(decoded.boundary.last.value,1U);
    auto next=JournalFile::create_new(path,header());
    CHECK_EQ(next.result.error,JournalFileError::FileAlreadyExists);
    CHECK(read_all(path)==run.bytes);
}
TEST_CASE(JOURNAL_C2D_D5_exit_after_sync_before_ack){
    TempDir temp;
    const auto path=temp.path/"d5.journal";
    const auto encoded=encode_journal_batch(batch(),header());
    auto expected=encode_journal_file_header(header());
    expected.insert(expected.end(),encoded.bytes.begin(),encoded.bytes.end());
    const auto run=run_commit_child_scenario(path,"synced_before_ack");
    CHECK(run.completed);
    if(!run.completed)return;
    CHECK(run.bytes==expected);
    const auto bytes=std::span<const std::byte>(run.bytes);
    CHECK_EQ(decode_journal_file_header(bytes.first(journal_file_header_size)).error,JournalFormatError::None);
    const auto decoded=decode_journal_batch(bytes.subspan(journal_file_header_size),header());
    CHECK_EQ(decoded.error,JournalFormatError::None);
    CHECK_EQ(decoded.boundary.last.value,1U);
    auto next=JournalFile::create_new(path,header());
    CHECK_EQ(next.result.error,JournalFileError::FileAlreadyExists);
    CHECK(read_all(path)==run.bytes);
}
TEST_CASE(JOURNAL_C2D_D6_exit_after_ack){
    TempDir temp;
    const auto path=temp.path/"d6.journal";
    const auto encoded=encode_journal_batch(batch(),header());
    auto expected=encode_journal_file_header(header());
    expected.insert(expected.end(),encoded.bytes.begin(),encoded.bytes.end());
    const auto run=run_commit_child_scenario(path,"acknowledged");
    CHECK(run.completed);
    if(!run.completed)return;
    CHECK(run.bytes==expected);
    const auto bytes=std::span<const std::byte>(run.bytes);
    CHECK_EQ(decode_journal_file_header(bytes.first(journal_file_header_size)).error,JournalFormatError::None);
    const auto decoded=decode_journal_batch(bytes.subspan(journal_file_header_size),header());
    CHECK_EQ(decoded.error,JournalFormatError::None);
    CHECK_EQ(decoded.boundary.last.value,1U);
    auto next=JournalFile::create_new(path,header());
    CHECK_EQ(next.result.error,JournalFileError::FileAlreadyExists);
    CHECK(read_all(path)==run.bytes);
}
TEST_CASE(JOURNAL_C2D_D7A_group_before_sync_exit){
    TempDir temp;
    const auto path=temp.path/"d7a.journal";
    const auto a=encode_journal_batch(batch(1,1,0),header());
    const auto b=encode_journal_batch(batch(2,2,1),header());
    const auto c=encode_journal_batch(batch(3,3,2),header());
    auto expected=encode_journal_file_header(header());
    expected.insert(expected.end(),a.bytes.begin(),a.bytes.end());
    expected.insert(expected.end(),b.bytes.begin(),b.bytes.end());
    expected.insert(expected.end(),c.bytes.begin(),c.bytes.end());
    const auto run=run_commit_child_scenario(path,"group_before_sync");
    CHECK(run.completed);
    if(!run.completed)return;
    CHECK(run.bytes==expected);
    const auto bytes=std::span<const std::byte>(run.bytes);
    auto offset=journal_file_header_size;
    const auto da=decode_journal_batch(bytes.subspan(offset),header());
    CHECK_EQ(da.error,JournalFormatError::None);
    CHECK_EQ(da.boundary.batch.value,1U);
    offset+=da.consumed;
    const auto db=decode_journal_batch(bytes.subspan(offset),header());
    CHECK_EQ(db.error,JournalFormatError::None);
    CHECK_EQ(db.boundary.batch.value,2U);
    offset+=db.consumed;
    const auto dc=decode_journal_batch(bytes.subspan(offset),header());
    CHECK_EQ(dc.error,JournalFormatError::None);
    CHECK_EQ(dc.boundary.batch.value,3U);
    offset+=dc.consumed;
    CHECK_EQ(offset,bytes.size());
    auto next=JournalFile::create_new(path,header());
    CHECK_EQ(next.result.error,JournalFileError::FileAlreadyExists);
    CHECK(read_all(path)==run.bytes);
}
TEST_CASE(JOURNAL_C2D_D7B_group_synced_exit){
    TempDir temp;
    const auto path=temp.path/"d7b.journal";
    const auto a=encode_journal_batch(batch(1,1,0),header());
    const auto b=encode_journal_batch(batch(2,2,1),header());
    const auto c=encode_journal_batch(batch(3,3,2),header());
    auto expected=encode_journal_file_header(header());
    expected.insert(expected.end(),a.bytes.begin(),a.bytes.end());
    expected.insert(expected.end(),b.bytes.begin(),b.bytes.end());
    expected.insert(expected.end(),c.bytes.begin(),c.bytes.end());
    const auto run=run_commit_child_scenario(path,"group_synced");
    CHECK(run.completed);
    if(!run.completed)return;
    CHECK(run.bytes==expected);
    const auto bytes=std::span<const std::byte>(run.bytes);
    auto offset=journal_file_header_size;
    const auto da=decode_journal_batch(bytes.subspan(offset),header());
    CHECK_EQ(da.error,JournalFormatError::None);
    CHECK_EQ(da.boundary.batch.value,1U);
    offset+=da.consumed;
    const auto db=decode_journal_batch(bytes.subspan(offset),header());
    CHECK_EQ(db.error,JournalFormatError::None);
    CHECK_EQ(db.boundary.batch.value,2U);
    offset+=db.consumed;
    const auto dc=decode_journal_batch(bytes.subspan(offset),header());
    CHECK_EQ(dc.error,JournalFormatError::None);
    CHECK_EQ(dc.boundary.batch.value,3U);
    offset+=dc.consumed;
    CHECK_EQ(offset,bytes.size());
    auto next=JournalFile::create_new(path,header());
    CHECK_EQ(next.result.error,JournalFileError::FileAlreadyExists);
    CHECK(read_all(path)==run.bytes);
}
TEST_CASE(JOURNAL_C2D_D7C_group_partial_tail_exit){
    TempDir temp;
    const auto path=temp.path/"d7c.journal";
    const auto a=encode_journal_batch(batch(1,1,0),header());
    const auto b=encode_journal_batch(batch(2,2,1),header());
    const auto c=encode_journal_batch(batch(3,3,2),header());
    const auto c_prefix=journal_batch_header_size+5;
    auto expected=encode_journal_file_header(header());
    expected.insert(expected.end(),a.bytes.begin(),a.bytes.end());
    expected.insert(expected.end(),b.bytes.begin(),b.bytes.end());
    expected.insert(expected.end(),c.bytes.begin(),c.bytes.begin()+static_cast<std::ptrdiff_t>(c_prefix));
    const auto run=run_commit_child_scenario(path,"group_partial_tail");
    CHECK(run.completed);
    if(!run.completed)return;
    CHECK(run.bytes==expected);
    const auto bytes=std::span<const std::byte>(run.bytes);
    auto offset=journal_file_header_size;
    const auto da=decode_journal_batch(bytes.subspan(offset),header());
    CHECK_EQ(da.error,JournalFormatError::None);
    CHECK_EQ(da.boundary.batch.value,1U);
    offset+=da.consumed;
    const auto db=decode_journal_batch(bytes.subspan(offset),header());
    CHECK_EQ(db.error,JournalFormatError::None);
    CHECK_EQ(db.boundary.batch.value,2U);
    offset+=db.consumed;
    CHECK_EQ(decode_journal_batch(bytes.subspan(offset),header()).error,JournalFormatError::Truncated);
    auto next=JournalFile::create_new(path,header());
    CHECK_EQ(next.result.error,JournalFileError::FileAlreadyExists);
    CHECK(read_all(path)==run.bytes);
}
