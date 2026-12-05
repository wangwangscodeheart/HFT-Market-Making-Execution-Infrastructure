#include "p03/journal_file.hpp"
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <memory>
#include <span>
#include <string>
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

namespace {
struct ChildIo final : p03::detail::JournalFileIo {
    HANDLE handle{INVALID_HANDLE_VALUE};
    std::filesystem::path phase;
    std::string scenario;
    void report(const std::string& token) const {
        std::ofstream out(phase,std::ios::binary|std::ios::trunc);
        out<<token<<'\n';
        out.flush();
        out.close();
        Sleep(INFINITE);
    }
    p03::detail::JournalIoCreate create_new(const std::filesystem::path& path,std::uint32_t& os_error) override {
        const HANDLE opened=CreateFileW(path.c_str(),GENERIC_WRITE,0,nullptr,CREATE_NEW,
            FILE_ATTRIBUTE_NORMAL|FILE_FLAG_WRITE_THROUGH,nullptr);
        if(opened==INVALID_HANDLE_VALUE){
            os_error=static_cast<std::uint32_t>(GetLastError());
            return {{},p03::JournalFileError::CreateFailed,os_error};
        }
        handle=opened;
        if(scenario=="created")report("created");
        os_error=0;
        return {opened,p03::JournalFileError::None,0};
    }
    bool write(void*,std::span<const std::byte> data,std::size_t& written,std::uint32_t& os_error) override {
        const std::size_t limit=scenario=="partial"?std::min<std::size_t>(64,data.size()):data.size();
        std::size_t offset{};
        while(offset<limit){
            DWORD count{};
            if(!WriteFile(handle,data.data()+offset,static_cast<DWORD>(limit-offset),&count,nullptr)){
                written=offset;
                os_error=static_cast<std::uint32_t>(GetLastError());
                return false;
            }
            if(count==0){
                written=offset;
                os_error=ERROR_WRITE_FAULT;
                return false;
            }
            offset+=count;
        }
        written=offset;
        os_error=0;
        if(scenario=="partial")report("partial:"+std::to_string(offset));
        if(scenario=="header_written")report("header_written");
        return true;
    }
    bool flush(void*,std::uint32_t& os_error) override {
        if(!FlushFileBuffers(handle)){
            os_error=static_cast<std::uint32_t>(GetLastError());
            return false;
        }
        os_error=0;
        if(scenario=="flushed")report("flushed");
        return true;
    }
    bool close(void*,std::uint32_t& os_error) override {
        if(handle==INVALID_HANDLE_VALUE){os_error=0;return true;}
        const bool ok=CloseHandle(handle)!=FALSE;
        os_error=ok?0:static_cast<std::uint32_t>(GetLastError());
        handle=INVALID_HANDLE_VALUE;
        return ok;
    }
};
}
int main(int argc,char** argv){
    if(argc!=4)return 2;
    const std::filesystem::path path(argv[1]);
    const std::string scenario(argv[2]);
    const std::filesystem::path phase(argv[3]);
    auto io=std::make_shared<ChildIo>();
    io->phase=phase;
    io->scenario=scenario;
    p03::JournalFileOptions options;
    options.io=io;
    const p03::JournalFileHeader header{{"c1c.child.journal"},{1},
        p03::journal_max_record_payload,p03::journal_max_batch_bytes};
    const auto created=p03::JournalFile::create_new(path,header,std::move(options));
    std::ofstream out(phase,std::ios::binary|std::ios::trunc);
    out<<"returned:"<<static_cast<int>(created.result.error)<<'\n';
    out.flush();
    out.close();
    Sleep(INFINITE);
    return 0;
}
