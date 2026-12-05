#include "p03/journal_file_sink.hpp"
#include "p03/journal_writer.hpp"
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <limits>
#include <memory>
#include <span>
#include <string>
#include <utility>
#include <vector>
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

namespace {
void report(const std::filesystem::path& phase,const std::string& token){
    std::ofstream out(phase,std::ios::binary|std::ios::trunc);
    out<<token<<'\n';
    out.flush();
    out.close();
    Sleep(INFINITE);
}
p03::JournalIdentity identity(){return {{"c2b.test.journal"},{1}};}
p03::JournalFileHeader header(){return {{"c2b.test.journal"},{1},
    p03::journal_max_record_payload,p03::journal_max_batch_bytes};}
p03::JournalBatch batch(std::uint64_t sequence=1,std::uint64_t batch_no=1,std::uint64_t previous=0){
    p03::JournalBatch result;result.writer=identity();result.batch={batch_no};result.previous_last={previous};
    result.records.push_back({p03::JournalRecordType::TxInput,1,{sequence},
        std::vector<std::byte>(4,std::byte{1})});
    return result;
}
struct LimitedSink final : p03::JournalSyncSink {
    p03::JournalFileSink& base;
    std::filesystem::path phase;
    std::string token;
    std::size_t limit{std::numeric_limits<std::size_t>::max()};
    std::size_t written{};
    bool reported{};
    bool limit_active{true};
    LimitedSink(p03::JournalFileSink& file,std::filesystem::path phase,std::string token,std::size_t limit)
        :base(file),phase(std::move(phase)),token(std::move(token)),limit(limit){}
    p03::JournalWriteResult write(std::span<const std::byte> data) override {
        const auto remaining=limit-written;
        const auto count=limit_active?std::min(data.size(),remaining):data.size();
        const auto result=base.write(data.first(count));
        if(!result.failed)written+=result.written;
        if(limit_active && !reported && written>=limit){
            reported=true;
            report(phase,token);
        }
        return result;
    }
    void activate(std::size_t new_limit){limit=new_limit;written=0;reported=false;limit_active=true;}
    p03::JournalSyncResult sync() override {return base.sync();}
    bool ready() const noexcept override {return base.ready();}
};
struct CountingIo final : p03::detail::JournalFileIo {
    HANDLE handle{INVALID_HANDLE_VALUE};
    std::size_t writes{},flushes{};
    p03::detail::JournalIoCreate create_new(const std::filesystem::path& path,std::uint32_t& os_error) override {
        const HANDLE opened=CreateFileW(path.c_str(),GENERIC_WRITE,0,nullptr,CREATE_NEW,
            FILE_ATTRIBUTE_NORMAL|FILE_FLAG_WRITE_THROUGH,nullptr);
        if(opened==INVALID_HANDLE_VALUE){
            os_error=static_cast<std::uint32_t>(GetLastError());
            return {{},p03::JournalFileError::CreateFailed,os_error};
        }
        handle=opened;
        os_error=0;
        return {opened,p03::JournalFileError::None,0};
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
    p03::JournalFileCreateResult created;
    std::shared_ptr<CountingIo> counting;
    if(scenario=="acknowledged"){
        counting=std::make_shared<CountingIo>();
        p03::JournalFileOptions options;
        options.io=counting;
        created=p03::JournalFile::create_new(path,header(),std::move(options));
    }else{
        created=p03::JournalFile::create_new(path,header());
    }
    if(created.result.error!=p03::JournalFileError::None || !created.file){
        report(phase,"create_failed");
        return 0;
    }
    if(scenario=="header_ready"){
        report(phase,"header_ready");
    }
    p03::JournalFileSink base(*created.file);
    const auto encoded=p03::encode_journal_batch(batch(),header());
    if(encoded.error!=p03::JournalFormatError::None){
        report(phase,"encode_failed");
    }
    if(scenario=="partial_record"){
        LimitedSink sink(base,phase,"partial_record",p03::journal_batch_header_size+5);
        p03::JournalWriter writer(sink,{identity(),3,header()});
        (void)writer.append(batch());
        report(phase,"returned");
    }
    if(scenario=="partial_trailer"){
        const auto limit=encoded.bytes.size()-p03::journal_batch_trailer_size+10;
        LimitedSink sink(base,phase,"partial_trailer",limit);
        p03::JournalWriter writer(sink,{identity(),3,header()});
        (void)writer.append(batch());
        report(phase,"returned");
    }
    if(scenario=="batch_written"){
        p03::JournalWriter writer(base,{identity(),3,header()});
        const auto result=writer.append(batch());
        report(phase,result.error==p03::JournalAppendError::None?"batch_written":"append_failed");
    }
    if(scenario=="synced_before_ack"){
        p03::JournalWriter writer(base,{identity(),3,header()});
        if(writer.append(batch()).error!=p03::JournalAppendError::None)report(phase,"append_failed");
        const auto synced=writer.sync_durable();
        if(synced.error!=p03::JournalSyncError::None || !synced.synced ||
           synced.durable_sequence!=synced.written_sequence)report(phase,"sync_failed");
        if(writer.snapshot().acknowledged_sequence!=0)report(phase,"ack_not_zero");
        report(phase,"synced_before_ack");
    }
    if(scenario=="acknowledged"){
        p03::JournalWriter writer(base,{identity(),3,header()});
        if(writer.append(batch()).error!=p03::JournalAppendError::None)report(phase,"append_failed");
        const auto synced=writer.sync_durable();
        if(synced.error!=p03::JournalSyncError::None || !synced.synced ||
           synced.durable_sequence!=synced.written_sequence)report(phase,"sync_failed");
        const auto writes=counting->writes;
        const auto flushes=counting->flushes;
        const p03::JournalDurabilityAcknowledgement acknowledgement{identity(),{1},{1}};
        const auto acknowledged=writer.acknowledge(acknowledgement);
        if(acknowledged.status!=p03::JournalAckStatus::Accepted ||
           acknowledged.acknowledged_sequence!=1)report(phase,"ack_failed");
        if(counting->writes!=writes || counting->flushes!=flushes)report(phase,"ack_io");
        report(phase,"acknowledged");
    }
    if(scenario=="group_before_sync"){
        p03::JournalWriter writer(base,{identity(),3,header()});
        if(writer.append(batch(1,1,0)).error!=p03::JournalAppendError::None)report(phase,"append_a_failed");
        if(writer.append(batch(2,2,1)).error!=p03::JournalAppendError::None)report(phase,"append_b_failed");
        if(writer.append(batch(3,3,2)).error!=p03::JournalAppendError::None)report(phase,"append_c_failed");
        if(writer.snapshot().written_sequence!=3 || writer.snapshot().durable_sequence!=0)
            report(phase,"state_failed");
        report(phase,"group_before_sync");
    }
    if(scenario=="group_synced"){
        p03::JournalWriter writer(base,{identity(),3,header()});
        if(writer.append(batch(1,1,0)).error!=p03::JournalAppendError::None)report(phase,"append_a_failed");
        if(writer.append(batch(2,2,1)).error!=p03::JournalAppendError::None)report(phase,"append_b_failed");
        if(writer.append(batch(3,3,2)).error!=p03::JournalAppendError::None)report(phase,"append_c_failed");
        const auto synced=writer.sync_durable();
        if(synced.error!=p03::JournalSyncError::None || !synced.synced ||
           synced.durable_sequence!=3)report(phase,"sync_failed");
        if(writer.snapshot().acknowledged_sequence!=0)report(phase,"ack_not_zero");
        report(phase,"group_synced");
    }
    if(scenario=="group_partial_tail"){
        LimitedSink sink(base,phase,"group_partial_tail",std::numeric_limits<std::size_t>::max());
        sink.limit_active=false;
        p03::JournalWriter writer(sink,{identity(),3,header()});
        if(writer.append(batch(1,1,0)).error!=p03::JournalAppendError::None)report(phase,"append_a_failed");
        if(writer.append(batch(2,2,1)).error!=p03::JournalAppendError::None)report(phase,"append_b_failed");
        const auto synced=writer.sync_durable();
        if(synced.error!=p03::JournalSyncError::None || !synced.synced ||
           synced.durable_sequence!=2)report(phase,"sync_failed");
        sink.activate(p03::journal_batch_header_size+5);
        (void)writer.append(batch(3,3,2));
        report(phase,"returned");
    }
    report(phase,"unknown");
    return 0;
}
