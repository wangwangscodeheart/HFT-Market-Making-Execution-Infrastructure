#include "test.hpp"
#include "p03/journal_file.hpp"
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <limits>
#include <memory>
#include <new>
#include <span>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

namespace { std::atomic<bool> fail_next_scalar_new{false}; }
void* operator new(std::size_t size){
    if(fail_next_scalar_new.exchange(false))throw std::bad_alloc();
    if(size==0)size=1;
    if(void* value=std::malloc(size))return value;
    throw std::bad_alloc();
}
void operator delete(void* value) noexcept {std::free(value);}
void operator delete(void* value,std::size_t) noexcept {std::free(value);}

using namespace p03;
namespace {
JournalFileHeader header(){return {{"c1b.test.journal"},{1},journal_max_record_payload,journal_max_batch_bytes};}
JournalFileHeader child_header(){return {{"c1c.child.journal"},{1},journal_max_record_payload,journal_max_batch_bytes};}
std::vector<std::byte> read_all(const std::filesystem::path& path){
    std::ifstream in(path,std::ios::binary|std::ios::ate);
    if(!in)return {};
    const auto size=in.tellg();
    in.seekg(0);
    std::vector<std::byte> bytes(static_cast<std::size_t>(size));
    in.read(reinterpret_cast<char*>(bytes.data()),size);
    return bytes;
}
void write_all_file(const std::filesystem::path& path,std::span<const std::byte> bytes){
    std::ofstream out(path,std::ios::binary);
    out.write(reinterpret_cast<const char*>(bytes.data()),static_cast<std::streamsize>(bytes.size()));
}
struct TempDir {
    std::filesystem::path path;
    TempDir(){
        static std::size_t serial{};
        const auto stamp=std::chrono::steady_clock::now().time_since_epoch().count();
        path=std::filesystem::temp_directory_path()/("p03_c1b_"+std::to_string(stamp)+"_"+std::to_string(++serial));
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
std::filesystem::path child_probe_path(){
    return executable_directory()/L"p03_journal_file_crash_probe.exe";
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
        if(WaitForSingleObject(info.hProcess,0)!=WAIT_OBJECT_0)TerminateProcess(info.hProcess,0xC1C0);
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
ChildRun run_child_scenario(const std::filesystem::path& path,const std::string& scenario){
    ChildRun run;
    const auto child=child_probe_path();
    CHECK(std::filesystem::exists(child));
    const auto phase=path.parent_path()/(path.filename().wstring()+L".phase");
    ChildProcess process;
    const std::wstring command=quote_path(child)+L" "+quote_path(path)+L" "+quote_ascii(scenario)+L" "+quote_path(phase);
    if(!process.start(child,command)){CHECK(false);return run;}
    const std::string expected=scenario=="partial"?"partial:64":scenario;
    if(!process.wait_for_phase(phase,expected,10000)){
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
    CHECK_EQ(run.exit_code,static_cast<DWORD>(0xC1C0));
    return run;
}
struct FakeIo final : detail::JournalFileIo {
    int fake_handle{};
    std::size_t creates{},writes{},flushes{},closes{};
    bool fail_create{};
    JournalFileError create_error{JournalFileError::None};
    std::uint32_t create_os{};
    bool fail_write{};
    std::uint32_t write_os{};
    bool zero_first{},zero_always{},over_report{};
    std::size_t max_first_write{std::numeric_limits<std::size_t>::max()};
    std::size_t fail_after{std::numeric_limits<std::size_t>::max()};
    bool fail_flush{};
    std::uint32_t flush_os{};
    bool fail_close{};
    std::uint32_t close_os{};
    bool throw_before_close{};
    bool throw_after_close{};
    bool bad_alloc_before_close{};
    bool bad_alloc_after_close{};
    std::vector<std::byte> bytes;
    detail::JournalIoCreate create_new(const std::filesystem::path&,std::uint32_t& os_error) override {
        ++creates;
        if(fail_create){os_error=create_os;return {{},create_error,create_os};}
        os_error=0;
        return {&fake_handle,JournalFileError::None,0};
    }
    bool write(void*,std::span<const std::byte> data,std::size_t& written,std::uint32_t& os_error) override {
        ++writes;
        if(fail_write){written=0;os_error=write_os;return false;}
        if(zero_always || (zero_first && writes==1)){zero_first=false;written=0;os_error=0;return true;}
        if(bytes.size()>=fail_after){written=0;os_error=write_os;return false;}
        const auto remaining=fail_after-bytes.size();
        const auto count=std::min({data.size(),max_first_write,remaining});
        bytes.insert(bytes.end(),data.begin(),data.begin()+static_cast<std::ptrdiff_t>(count));
        if(over_report){written=data.size()+1;os_error=0;return true;}
        written=count;
        os_error=0;
        return true;
    }
    bool flush(void*,std::uint32_t& os_error) override {
        ++flushes;
        if(fail_flush){os_error=flush_os;return false;}
        os_error=0;
        return true;
    }
    bool close(void*,std::uint32_t& os_error) override {
        if(bad_alloc_before_close)throw std::bad_alloc();
        if(throw_before_close)throw std::runtime_error("close before");
        ++closes;
        if(bad_alloc_after_close)throw std::bad_alloc();
        if(throw_after_close)throw std::runtime_error("close after");
        if(fail_close){os_error=close_os;return false;}
        os_error=0;
        return true;
    }
};
std::shared_ptr<FakeIo> fake_io(){
    auto fake=std::make_shared<FakeIo>();
    return fake;
}
struct RealFileIo final : detail::JournalFileIo {
    HANDLE handle{INVALID_HANDLE_VALUE};
    std::size_t creates{},closes{};
    detail::JournalIoCreate create_new(const std::filesystem::path& path,std::uint32_t& os_error) override {
        ++creates;
        const HANDLE opened=CreateFileW(path.c_str(),GENERIC_WRITE,0,nullptr,CREATE_NEW,
            FILE_ATTRIBUTE_NORMAL,nullptr);
        if(opened==INVALID_HANDLE_VALUE){
            os_error=static_cast<std::uint32_t>(GetLastError());
            return {{},JournalFileError::CreateFailed,os_error};
        }
        handle=opened;
        fail_next_scalar_new.store(true);
        os_error=0;
        return {opened,JournalFileError::None,0};
    }
    bool write(void*,std::span<const std::byte> data,std::size_t& written,std::uint32_t& os_error) override {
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
struct FaultingRealIo final : detail::JournalFileIo {
    HANDLE handle{INVALID_HANDLE_VALUE};
    std::size_t creates{},write_attempts{},writes{},flush_attempts{},flushes{},closes{};
    bool throw_before_create{};
    bool throw_after_create{};
    bool throw_before_write{};
    std::size_t write_prefix{std::numeric_limits<std::size_t>::max()};
    bool throw_after_partial{};
    bool throw_before_flush{};
    bool throw_after_flush{};
    detail::JournalIoCreate create_new(const std::filesystem::path& path,std::uint32_t& os_error) override {
        ++creates;
        if(throw_before_create)throw std::runtime_error("create before");
        const HANDLE opened=CreateFileW(path.c_str(),GENERIC_WRITE,0,nullptr,CREATE_NEW,
            FILE_ATTRIBUTE_NORMAL,nullptr);
        if(opened==INVALID_HANDLE_VALUE){
            os_error=static_cast<std::uint32_t>(GetLastError());
            return {{},JournalFileError::CreateFailed,os_error};
        }
        if(throw_after_create){
            CloseHandle(opened);
            ++closes;
            throw std::runtime_error("create after");
        }
        handle=opened;
        os_error=0;
        return {opened,JournalFileError::None,0};
    }
    bool write(void*,std::span<const std::byte> data,std::size_t& written,std::uint32_t& os_error) override {
        ++write_attempts;
        if(throw_before_write)throw std::runtime_error("write before");
        const auto count=std::min(data.size(),write_prefix);
        DWORD count_written{};
        if(count!=0){
            if(!WriteFile(handle,data.data(),static_cast<DWORD>(count),&count_written,nullptr)){
                written=0;
                os_error=static_cast<std::uint32_t>(GetLastError());
                return false;
            }
            ++writes;
        }
        if(throw_after_partial && count<data.size())throw std::runtime_error("write after partial");
        written=count_written;
        os_error=0;
        return true;
    }
    bool flush(void*,std::uint32_t& os_error) override {
        ++flush_attempts;
        if(throw_before_flush)throw std::runtime_error("flush before");
        if(!FlushFileBuffers(handle)){
            os_error=static_cast<std::uint32_t>(GetLastError());
            return false;
        }
        ++flushes;
        if(throw_after_flush)throw std::runtime_error("flush after");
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
JournalFileOptions options_with(std::shared_ptr<FakeIo> fake){
    JournalFileOptions options;
    options.io=std::move(fake);
    return options;
}
JournalFileOptions options_with(std::shared_ptr<RealFileIo> io){
    JournalFileOptions options;
    options.io=std::move(io);
    return options;
}
JournalFileOptions options_with(std::shared_ptr<FaultingRealIo> io){
    JournalFileOptions options;
    options.io=std::move(io);
    return options;
}
}

TEST_CASE(JOURNAL_FILE_create_new_writes_header_and_reads_back){
    TempDir temp;
    const auto path=temp.path/"new.journal";
    const auto source=header();
    auto created=JournalFile::create_new(path,source);
    CHECK_EQ(created.result.error,JournalFileError::None);
    CHECK(created.file);
    CHECK(created.file->ready());
    CHECK_EQ(created.result.state,JournalFileState::Ready);
    CHECK_EQ(created.result.bytes_written,journal_file_header_size);
    CHECK_EQ(created.file->close().error,JournalFileError::None);
    CHECK_EQ(std::filesystem::file_size(path),static_cast<std::uintmax_t>(journal_file_header_size));
    const auto bytes=read_all(path);
    CHECK(bytes==encode_journal_file_header(source));
    const auto decoded=decode_journal_file_header(bytes);
    CHECK_EQ(decoded.error,JournalFormatError::None);
    CHECK_EQ(decoded.header.journal.value,source.journal.value);
    CHECK_EQ(decoded.header.created_writer_epoch.value,source.created_writer_epoch.value);
}
TEST_CASE(JOURNAL_FILE_existing_file_is_rejected_without_modification){
    TempDir temp;
    const auto path=temp.path/"existing.journal";
    const std::vector<std::byte> sentinel{std::byte{1},std::byte{2},std::byte{3}};
    write_all_file(path,sentinel);
    auto created=JournalFile::create_new(path,header());
    CHECK_EQ(created.result.error,JournalFileError::FileAlreadyExists);
    CHECK(!created.file);
    CHECK(read_all(path)==sentinel);
}
TEST_CASE(JOURNAL_FILE_exclusive_handle_blocks_second_open){
    TempDir temp;
    const auto path=temp.path/"exclusive.journal";
    auto first=JournalFile::create_new(path,header());
    CHECK_EQ(first.result.error,JournalFileError::None);
    CHECK(first.file->ready());
    auto second=JournalFile::create_new(path,header());
    CHECK_EQ(second.result.error,JournalFileError::FileAlreadyExists);
    CHECK(!second.file);
    CHECK(first.file->ready());
    CHECK_EQ(first.file->close().error,JournalFileError::None);
}
TEST_CASE(JOURNAL_FILE_invalid_header_is_rejected_before_create){
    TempDir temp;
    auto check_invalid=[&](JournalFileHeader value,const std::filesystem::path& path){
        auto created=JournalFile::create_new(path,value);
        CHECK_EQ(created.result.error,JournalFileError::InvalidHeader);
        CHECK(!created.file);
        CHECK(!std::filesystem::exists(path));
    };
    auto empty=header();empty.journal.value.clear();check_invalid(empty,temp.path/"empty.journal");
    auto epoch=header();epoch.created_writer_epoch={0};check_invalid(epoch,temp.path/"epoch.journal");
    auto payload=header();payload.max_record_payload=0;check_invalid(payload,temp.path/"payload.journal");
    auto batch=header();batch.max_batch_bytes=journal_max_batch_bytes+1;check_invalid(batch,temp.path/"batch.journal");
    auto long_id=header();long_id.journal.value.assign(129,'x');check_invalid(long_id,temp.path/"long.journal");
}
TEST_CASE(JOURNAL_FILE_missing_directory_and_empty_path_are_classified){
    TempDir temp;
    const auto missing=temp.path/"missing"/"x.journal";
    auto created=JournalFile::create_new(missing,header());
    CHECK_EQ(created.result.error,JournalFileError::PathNotFound);
    CHECK(!created.file);
    CHECK(!std::filesystem::exists(missing));
    auto empty=JournalFile::create_new(std::filesystem::path{},header());
    CHECK_EQ(empty.result.error,JournalFileError::InvalidPath);
    CHECK(!empty.file);
}
TEST_CASE(JOURNAL_FILE_exclusive_share_mode_rejects_open_existing){
    TempDir temp;
    const auto path=temp.path/"share.journal";
    const auto source=header();
    auto first=JournalFile::create_new(path,source);
    CHECK_EQ(first.result.error,JournalFileError::None);
    CHECK(first.file->ready());
    const HANDLE second=CreateFileW(path.c_str(),GENERIC_READ,
        FILE_SHARE_READ|FILE_SHARE_WRITE|FILE_SHARE_DELETE,nullptr,OPEN_EXISTING,FILE_ATTRIBUTE_NORMAL,nullptr);
    const DWORD error=GetLastError();
    CHECK(second==INVALID_HANDLE_VALUE);
    CHECK_EQ(error,static_cast<DWORD>(ERROR_SHARING_VIOLATION));
    CHECK(first.file->ready());
    CHECK_EQ(first.file->close().error,JournalFileError::None);
    CHECK_EQ(std::filesystem::file_size(path),static_cast<std::uintmax_t>(journal_file_header_size));
    const HANDLE read=CreateFileW(path.c_str(),GENERIC_READ,FILE_SHARE_READ,nullptr,OPEN_EXISTING,
        FILE_ATTRIBUTE_NORMAL,nullptr);
    CHECK(read!=INVALID_HANDLE_VALUE);
    if(read!=INVALID_HANDLE_VALUE)CloseHandle(read);
    CHECK(read_all(path)==encode_journal_file_header(source));
}
TEST_CASE(JOURNAL_FILE_seam_create_throws_before_create){
    TempDir temp;
    const auto path=temp.path/"create-before.journal";
    auto io=std::make_shared<FaultingRealIo>();io->throw_before_create=true;
    auto created=JournalFile::create_new(path,header(),options_with(io));
    CHECK_EQ(created.result.error,JournalFileError::InternalFailure);
    CHECK_EQ(created.result.stage,JournalFileStage::Create);
    CHECK(!created.file);
    CHECK_EQ(io->creates,1U);
    CHECK(!std::filesystem::exists(path));
}
TEST_CASE(JOURNAL_FILE_seam_create_throws_after_create_closes_handle){
    TempDir temp;
    const auto path=temp.path/"create-after.journal";
    auto io=std::make_shared<FaultingRealIo>();io->throw_after_create=true;
    auto created=JournalFile::create_new(path,header(),options_with(io));
    CHECK_EQ(created.result.error,JournalFileError::InternalFailure);
    CHECK_EQ(created.result.stage,JournalFileStage::Create);
    CHECK(!created.file);
    CHECK_EQ(io->creates,1U);
    CHECK_EQ(io->closes,1U);
    CHECK(std::filesystem::exists(path));
    CHECK_EQ(std::filesystem::file_size(path),0U);
    const HANDLE probe=CreateFileW(path.c_str(),GENERIC_READ,
        FILE_SHARE_READ|FILE_SHARE_WRITE|FILE_SHARE_DELETE,nullptr,OPEN_EXISTING,FILE_ATTRIBUTE_NORMAL,nullptr);
    CHECK(probe!=INVALID_HANDLE_VALUE);
    if(probe!=INVALID_HANDLE_VALUE)CloseHandle(probe);
    auto next=JournalFile::create_new(path,header());
    CHECK_EQ(next.result.error,JournalFileError::FileAlreadyExists);
    CHECK(!next.file);
}
TEST_CASE(JOURNAL_FILE_seam_write_throws_before_write_is_fail_closed){
    TempDir temp;
    const auto path=temp.path/"write-before.journal";
    auto io=std::make_shared<FaultingRealIo>();io->throw_before_write=true;
    auto created=JournalFile::create_new(path,header(),options_with(io));
    CHECK_EQ(created.result.error,JournalFileError::InternalFailure);
    CHECK_EQ(created.result.stage,JournalFileStage::HeaderWrite);
    CHECK(created.file);
    CHECK_EQ(created.file->state(),JournalFileState::Failed);
    CHECK(!created.file->ready());
    CHECK_EQ(io->write_attempts,1U);
    CHECK_EQ(io->writes,0U);
    CHECK_EQ(io->flush_attempts,0U);
    CHECK_EQ(created.file->close().error,JournalFileError::None);
    CHECK_EQ(io->closes,1U);
    CHECK_EQ(std::filesystem::file_size(path),0U);
    auto next=JournalFile::create_new(path,header());
    CHECK_EQ(next.result.error,JournalFileError::FileAlreadyExists);
}
TEST_CASE(JOURNAL_FILE_seam_write_throws_after_partial_preserves_prefix){
    TempDir temp;
    const auto path=temp.path/"write-partial.journal";
    auto io=std::make_shared<FaultingRealIo>();io->write_prefix=64;io->throw_after_partial=true;
    auto created=JournalFile::create_new(path,header(),options_with(io));
    CHECK_EQ(created.result.error,JournalFileError::InternalFailure);
    CHECK_EQ(created.result.stage,JournalFileStage::HeaderWrite);
    CHECK(created.file);
    CHECK_EQ(created.file->state(),JournalFileState::Failed);
    CHECK(!created.file->ready());
    CHECK_EQ(io->write_attempts,1U);
    CHECK_EQ(io->writes,1U);
    CHECK_EQ(io->flush_attempts,0U);
    CHECK_EQ(created.file->close().error,JournalFileError::None);
    CHECK_EQ(io->closes,1U);
    const auto expected=encode_journal_file_header(header());
    const auto residual=read_all(path);
    CHECK_EQ(residual.size(),64U);
    CHECK(std::equal(residual.begin(),residual.end(),expected.begin()));
    auto next=JournalFile::create_new(path,header());
    CHECK_EQ(next.result.error,JournalFileError::FileAlreadyExists);
    CHECK_EQ(std::filesystem::file_size(path),64U);
}
TEST_CASE(JOURNAL_FILE_seam_flush_throws_before_flush_is_fail_closed){
    TempDir temp;
    const auto path=temp.path/"flush-before.journal";
    auto io=std::make_shared<FaultingRealIo>();io->throw_before_flush=true;
    auto created=JournalFile::create_new(path,header(),options_with(io));
    CHECK_EQ(created.result.error,JournalFileError::InternalFailure);
    CHECK_EQ(created.result.stage,JournalFileStage::HeaderSync);
    CHECK(created.file);
    CHECK_EQ(created.file->state(),JournalFileState::Failed);
    CHECK(!created.file->ready());
    CHECK_EQ(io->flush_attempts,1U);
    CHECK_EQ(io->flushes,0U);
    CHECK_EQ(created.file->close().error,JournalFileError::None);
    CHECK_EQ(io->closes,1U);
    CHECK_EQ(std::filesystem::file_size(path),static_cast<std::uintmax_t>(journal_file_header_size));
    auto next=JournalFile::create_new(path,header());
    CHECK_EQ(next.result.error,JournalFileError::FileAlreadyExists);
}
TEST_CASE(JOURNAL_FILE_seam_flush_throws_after_flush_is_fail_closed){
    TempDir temp;
    const auto path=temp.path/"flush-after.journal";
    auto io=std::make_shared<FaultingRealIo>();io->throw_after_flush=true;
    auto created=JournalFile::create_new(path,header(),options_with(io));
    CHECK_EQ(created.result.error,JournalFileError::InternalFailure);
    CHECK_EQ(created.result.stage,JournalFileStage::HeaderSync);
    CHECK(created.file);
    CHECK_EQ(created.file->state(),JournalFileState::Failed);
    CHECK(!created.file->ready());
    CHECK_EQ(io->flush_attempts,1U);
    CHECK_EQ(io->flushes,1U);
    CHECK_EQ(created.file->close().error,JournalFileError::None);
    CHECK_EQ(io->closes,1U);
    CHECK_EQ(std::filesystem::file_size(path),static_cast<std::uintmax_t>(journal_file_header_size));
    auto next=JournalFile::create_new(path,header());
    CHECK_EQ(next.result.error,JournalFileError::FileAlreadyExists);
}
TEST_CASE(JOURNAL_FILE_CHILD_exit_after_create_leaves_non_journal){
    TempDir temp;
    const auto path=temp.path/"child-created.journal";
    const auto run=run_child_scenario(path,"created");
    CHECK(run.completed);
    if(!run.completed)return;
    CHECK_EQ(run.bytes.size(),0U);
    CHECK_EQ(decode_journal_file_header(run.bytes).error,JournalFormatError::Truncated);
    auto next=JournalFile::create_new(path,child_header());
    CHECK_EQ(next.result.error,JournalFileError::FileAlreadyExists);
    CHECK_EQ(std::filesystem::file_size(path),0U);
    CHECK(read_all(path)==run.bytes);
}
TEST_CASE(JOURNAL_FILE_CHILD_exit_after_partial_header_preserves_prefix){
    TempDir temp;
    const auto path=temp.path/"child-partial.journal";
    const auto run=run_child_scenario(path,"partial");
    CHECK(run.completed);
    if(!run.completed)return;
    const auto expected=encode_journal_file_header(child_header());
    CHECK_EQ(run.bytes.size(),64U);
    CHECK(std::equal(run.bytes.begin(),run.bytes.end(),expected.begin()));
    CHECK_EQ(decode_journal_file_header(run.bytes).error,JournalFormatError::Truncated);
    auto next=JournalFile::create_new(path,child_header());
    CHECK_EQ(next.result.error,JournalFileError::FileAlreadyExists);
    CHECK_EQ(std::filesystem::file_size(path),64U);
    CHECK(read_all(path)==run.bytes);
}
TEST_CASE(JOURNAL_FILE_CHILD_exit_after_full_header_before_flush_is_not_durable){
    TempDir temp;
    const auto path=temp.path/"child-header.journal";
    const auto run=run_child_scenario(path,"header_written");
    CHECK(run.completed);
    if(!run.completed)return;
    const auto expected=encode_journal_file_header(child_header());
    CHECK_EQ(run.bytes.size(),journal_file_header_size);
    CHECK(run.bytes==expected);
    const auto decoded=decode_journal_file_header(run.bytes);
    CHECK_EQ(decoded.error,JournalFormatError::None);
    CHECK_EQ(decoded.header.journal.value,child_header().journal.value);
    CHECK_EQ(decoded.header.created_writer_epoch.value,child_header().created_writer_epoch.value);
    CHECK_EQ(decoded.header.max_record_payload,child_header().max_record_payload);
    CHECK_EQ(decoded.header.max_batch_bytes,child_header().max_batch_bytes);
    auto next=JournalFile::create_new(path,child_header());
    CHECK_EQ(next.result.error,JournalFileError::FileAlreadyExists);
    CHECK_EQ(std::filesystem::file_size(path),static_cast<std::uintmax_t>(journal_file_header_size));
    CHECK(read_all(path)==run.bytes);
}
TEST_CASE(JOURNAL_FILE_CHILD_exit_after_flush_preserves_readable_header){
    TempDir temp;
    const auto path=temp.path/"child-flushed.journal";
    const auto run=run_child_scenario(path,"flushed");
    CHECK(run.completed);
    if(!run.completed)return;
    const auto expected=encode_journal_file_header(child_header());
    CHECK_EQ(run.bytes.size(),journal_file_header_size);
    CHECK(run.bytes==expected);
    const auto decoded=decode_journal_file_header(run.bytes);
    CHECK_EQ(decoded.error,JournalFormatError::None);
    CHECK_EQ(decoded.header.journal.value,child_header().journal.value);
    CHECK_EQ(decoded.header.created_writer_epoch.value,child_header().created_writer_epoch.value);
    CHECK_EQ(decoded.header.max_record_payload,child_header().max_record_payload);
    CHECK_EQ(decoded.header.max_batch_bytes,child_header().max_batch_bytes);
    auto next=JournalFile::create_new(path,child_header());
    CHECK_EQ(next.result.error,JournalFileError::FileAlreadyExists);
    CHECK_EQ(std::filesystem::file_size(path),static_cast<std::uintmax_t>(journal_file_header_size));
    CHECK(read_all(path)==run.bytes);
}
TEST_CASE(JOURNAL_FILE_fake_short_write_completes){
    auto fake=fake_io();fake->max_first_write=1;
    auto created=JournalFile::create_new("fake.journal",header(),options_with(fake));
    CHECK_EQ(created.result.error,JournalFileError::None);
    CHECK(created.file->ready());
    CHECK(fake->bytes==encode_journal_file_header(header()));
    CHECK_EQ(created.file->close().error,JournalFileError::None);
    CHECK_EQ(fake->closes,1U);
}
TEST_CASE(JOURNAL_FILE_fake_zero_progress_is_rejected){
    auto fake=fake_io();fake->zero_always=true;
    auto created=JournalFile::create_new("fake.journal",header(),options_with(fake));
    CHECK_EQ(created.result.error,JournalFileError::ZeroProgress);
    CHECK(created.file);
    CHECK_EQ(created.file->state(),JournalFileState::Failed);
    CHECK(!created.file->ready());
    CHECK_EQ(created.file->close().error,JournalFileError::None);
    CHECK_EQ(fake->closes,1U);
}
TEST_CASE(JOURNAL_FILE_fake_write_failure_is_rejected){
    auto fake=fake_io();fake->fail_write=true;fake->write_os=5;
    auto created=JournalFile::create_new("fake.journal",header(),options_with(fake));
    CHECK_EQ(created.result.error,JournalFileError::WriteFailed);
    CHECK_EQ(created.result.os_error,5U);
    CHECK_EQ(created.file->state(),JournalFileState::Failed);
    CHECK(!created.file->ready());
}
TEST_CASE(JOURNAL_FILE_fake_flush_failure_is_rejected){
    auto fake=fake_io();fake->fail_flush=true;fake->flush_os=6;
    auto created=JournalFile::create_new("fake.journal",header(),options_with(fake));
    CHECK_EQ(created.result.error,JournalFileError::SyncFailed);
    CHECK_EQ(created.result.os_error,6U);
    CHECK_EQ(created.file->state(),JournalFileState::Failed);
    CHECK(!created.file->ready());
    CHECK_EQ(fake->flushes,1U);
}
TEST_CASE(JOURNAL_FILE_fake_partial_write_preserves_residual){
    auto fake=fake_io();fake->fail_after=100;
    auto created=JournalFile::create_new("fake.journal",header(),options_with(fake));
    CHECK_EQ(created.result.error,JournalFileError::WriteFailed);
    CHECK_EQ(created.file->state(),JournalFileState::Failed);
    CHECK_EQ(fake->bytes.size(),100U);
    CHECK_EQ(created.file->close().error,JournalFileError::None);
}
TEST_CASE(JOURNAL_FILE_fake_overreported_write_is_rejected){
    auto fake=fake_io();fake->over_report=true;
    auto created=JournalFile::create_new("fake.journal",header(),options_with(fake));
    CHECK_EQ(created.result.error,JournalFileError::InternalFailure);
    CHECK_EQ(created.file->state(),JournalFileState::Failed);
    CHECK(!created.file->ready());
}
TEST_CASE(JOURNAL_FILE_fake_close_failure_is_not_repeated){
    auto fake=fake_io();fake->fail_close=true;fake->close_os=7;
    auto created=JournalFile::create_new("fake.journal",header(),options_with(fake));
    CHECK(created.file->ready());
    CHECK_EQ(created.file->close().error,JournalFileError::CloseFailed);
    CHECK_EQ(created.file->state(),JournalFileState::CloseFailed);
    CHECK_EQ(created.file->close().error,JournalFileError::CloseFailed);
    CHECK_EQ(fake->closes,1U);
    created.file.reset();
    CHECK_EQ(fake->closes,1U);
}
TEST_CASE(JOURNAL_FILE_close_success_is_idempotent_and_destructor_does_not_repeat){
    auto fake=fake_io();
    {
        auto created=JournalFile::create_new("fake.journal",header(),options_with(fake));
        CHECK(created.file->ready());
        CHECK_EQ(created.file->close().error,JournalFileError::None);
        CHECK_EQ(created.file->state(),JournalFileState::Closed);
        CHECK_EQ(created.file->close().error,JournalFileError::None);
        CHECK_EQ(fake->closes,1U);
    }
    CHECK_EQ(fake->closes,1U);
}
TEST_CASE(JOURNAL_FILE_close_exception_before_close_is_terminal_without_retry){
    auto fake=fake_io();fake->throw_before_close=true;
    auto created=JournalFile::create_new("fake.journal",header(),options_with(fake));
    CHECK(created.file->ready());
    CHECK_EQ(created.file->close().error,JournalFileError::CloseUnknown);
    CHECK_EQ(created.file->state(),JournalFileState::CloseUnknown);
    CHECK(!created.file->ready());
    CHECK_EQ(fake->closes,0U);
    CHECK_EQ(created.file->close().error,JournalFileError::CloseUnknown);
    CHECK_EQ(fake->closes,0U);
    created.file.reset();
    CHECK_EQ(fake->closes,0U);
}
TEST_CASE(JOURNAL_FILE_close_exception_after_close_is_not_retried_by_destructor){
    auto fake=fake_io();fake->throw_after_close=true;
    auto created=JournalFile::create_new("fake.journal",header(),options_with(fake));
    CHECK(created.file->ready());
    CHECK_EQ(created.file->close().error,JournalFileError::CloseUnknown);
    CHECK_EQ(created.file->state(),JournalFileState::CloseUnknown);
    CHECK(!created.file->ready());
    CHECK_EQ(fake->closes,1U);
    CHECK_EQ(created.file->close().error,JournalFileError::CloseUnknown);
    CHECK_EQ(fake->closes,1U);
    created.file.reset();
    CHECK_EQ(fake->closes,1U);
}
TEST_CASE(JOURNAL_FILE_close_bad_alloc_before_and_after_are_terminal_without_retry){
    auto before=fake_io();before->bad_alloc_before_close=true;
    auto first=JournalFile::create_new("fake.journal",header(),options_with(before));
    CHECK(first.file->ready());
    CHECK_EQ(first.file->close().error,JournalFileError::CloseUnknown);
    CHECK_EQ(first.file->state(),JournalFileState::CloseUnknown);
    CHECK_EQ(before->closes,0U);
    first.file.reset();
    CHECK_EQ(before->closes,0U);
    auto after=fake_io();after->bad_alloc_after_close=true;
    auto second=JournalFile::create_new("fake.journal",header(),options_with(after));
    CHECK(second.file->ready());
    CHECK_EQ(second.file->close().error,JournalFileError::CloseUnknown);
    CHECK_EQ(second.file->state(),JournalFileState::CloseUnknown);
    CHECK_EQ(after->closes,1U);
    second.file.reset();
    CHECK_EQ(after->closes,1U);
}
TEST_CASE(JOURNAL_FILE_move_transfers_handle_and_closes_once){
    auto fake=fake_io();
    auto created=JournalFile::create_new("fake.journal",header(),options_with(fake));
    CHECK(created.file->ready());
    JournalFile moved=std::move(*created.file);
    CHECK(moved.ready());
    CHECK_EQ(created.file->state(),JournalFileState::Invalid);
    CHECK_EQ(moved.close().error,JournalFileError::None);
    CHECK_EQ(fake->closes,1U);
}
TEST_CASE(JOURNAL_FILE_invalid_options_are_rejected){
    auto fake=fake_io();
    auto zero=options_with(fake);zero.max_zero_progress_retries=0;
    auto created=JournalFile::create_new("fake.journal",header(),std::move(zero));
    CHECK_EQ(created.result.error,JournalFileError::InvalidOptions);
    CHECK(!created.file);
    auto large=options_with(fake);large.max_zero_progress_retries=1001;
    created=JournalFile::create_new("fake.journal",header(),std::move(large));
    CHECK_EQ(created.result.error,JournalFileError::InvalidOptions);
    CHECK(!created.file);
    CHECK_EQ(fake->creates,0U);
}
TEST_CASE(JOURNAL_FILE_allocation_failure_closes_handle_and_keeps_residual){
    TempDir temp;
    const auto path=temp.path/"allocation.journal";
    auto io=std::make_shared<RealFileIo>();
    auto created=JournalFile::create_new(path,header(),options_with(io));
    CHECK_EQ(created.result.error,JournalFileError::AllocationFailure);
    CHECK(!created.file);
    CHECK_EQ(io->creates,1U);
    CHECK_EQ(io->closes,1U);
    CHECK(std::filesystem::exists(path));
    CHECK_EQ(std::filesystem::file_size(path),0U);
    const HANDLE probe=CreateFileW(path.c_str(),GENERIC_READ,
        FILE_SHARE_READ|FILE_SHARE_WRITE|FILE_SHARE_DELETE,nullptr,OPEN_EXISTING,FILE_ATTRIBUTE_NORMAL,nullptr);
    CHECK(probe!=INVALID_HANDLE_VALUE);
    if(probe!=INVALID_HANDLE_VALUE)CloseHandle(probe);
    auto next=JournalFile::create_new(path,header());
    CHECK_EQ(next.result.error,JournalFileError::FileAlreadyExists);
    CHECK(!next.file);
}
TEST_CASE(JOURNAL_FILE_write_all_and_sync_after_ready){
    TempDir temp;
    const auto path=temp.path/"write.journal";
    const auto source=header();
    auto created=JournalFile::create_new(path,source);
    CHECK(created.file->ready());
    const std::vector<std::byte> extra{std::byte{9},std::byte{8},std::byte{7}};
    CHECK_EQ(created.file->write_all(extra).error,JournalFileError::None);
    CHECK(created.file->ready());
    CHECK_EQ(created.file->sync().error,JournalFileError::None);
    CHECK_EQ(created.file->close().error,JournalFileError::None);
    auto expected=encode_journal_file_header(source);
    expected.insert(expected.end(),extra.begin(),extra.end());
    CHECK(read_all(path)==expected);
}
TEST_CASE(JOURNAL_FILE_handle_is_released){
    DWORD before{},after{};
    CHECK(GetProcessHandleCount(GetCurrentProcess(),&before));
    {
        TempDir temp;
        auto created=JournalFile::create_new(temp.path/"handle.journal",header());
        CHECK(created.file->ready());
        CHECK_EQ(created.file->close().error,JournalFileError::None);
    }
    CHECK(GetProcessHandleCount(GetCurrentProcess(),&after));
    CHECK_EQ(after,before);
}
