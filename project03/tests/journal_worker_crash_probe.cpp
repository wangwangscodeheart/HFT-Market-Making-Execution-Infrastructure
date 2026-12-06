#include "p03/journal_worker.hpp"
#include "p03/journal_format.hpp"
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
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
p03::JournalIdentity identity(){return {{"c3e3.crash.journal"},{1}};}
p03::JournalFileHeader header(){
    return {identity().journal,identity().writer_epoch,
        p03::journal_max_record_payload,p03::journal_max_batch_bytes};
}
p03::JournalBatch batch(std::uint64_t sequence,std::uint64_t batch_no,std::uint64_t previous){
    p03::JournalBatch result;
    result.writer=identity();
    result.batch={batch_no};
    result.previous_last={previous};
    result.records.push_back({p03::JournalRecordType::TxInput,1,{sequence},
        std::vector<std::byte>(4,std::byte{1})});
    return result;
}
void report(const std::filesystem::path& phase,const std::string& token){
    std::ofstream out(phase,std::ios::binary|std::ios::trunc);
    out<<token<<'\n';
    out.flush();
    out.close();
    Sleep(INFINITE);
}
// Real Win32 I/O with deterministic crash checkpoints. Processes are terminated
// by the parent while this probe is blocked inside the reported call.
struct CrashIo final : p03::detail::JournalFileIo {
    HANDLE handle{INVALID_HANDLE_VALUE};
    std::filesystem::path phase;
    std::string scenario;
    std::size_t writes{},flushes{};
    bool batch_limit_active{};
    std::size_t batch_limit{};
    std::size_t batch_bytes{};
    void report_now(const std::string& token){::report(phase,token);}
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
        if(batch_limit_active && writes>=2){
            const auto remaining=batch_limit-batch_bytes;
            const auto count=std::min<std::size_t>(data.size(),remaining);
            if(count>0){
                DWORD chunk{};
                if(!WriteFile(handle,data.data(),static_cast<DWORD>(count),&chunk,nullptr)){
                    written=0;
                    os_error=static_cast<std::uint32_t>(GetLastError());
                    return false;
                }
                batch_bytes+=chunk;
                written=chunk;
            }else{
                written=0;
            }
            os_error=0;
            if(batch_bytes>=batch_limit)report_now(scenario);
            return true;
        }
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
        if(scenario=="batch_written_no_sync" && flushes==2)report_now("batch_written_no_sync");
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

    auto io=std::make_shared<CrashIo>();
    io->phase=phase;
    io->scenario=scenario;
    if(scenario=="partial_record"){
        io->batch_limit_active=true;
        io->batch_limit=p03::journal_batch_header_size+5;
    }else if(scenario=="partial_trailer"){
        const auto encoded=p03::encode_journal_batch(batch(1,1,0),header());
        if(encoded.error!=p03::JournalFormatError::None)report(phase,"encode_failed");
        io->batch_limit_active=true;
        io->batch_limit=encoded.bytes.size()-p03::journal_batch_trailer_size+10;
    }

    p03::JournalWorkerConfig config;
    config.admission={header(),identity(),8,1U<<20,1U<<20};
    config.io=io;
    const auto takes=std::make_shared<std::atomic<int>>(0);
    if(scenario=="admission_only"){
        config.before_take_hook=[](){Sleep(INFINITE);};
    }else if(scenario=="queued_residue"){
        config.after_take_hook=[phase,takes](){
            if(++(*takes)==2)::report(phase,"queued_residue");
        };
    }else if(scenario=="synced_before_publish"){
        config.before_durable_publish_hook=[phase](){::report(phase,"synced_before_publish");};
    }

    auto created=p03::JournalWorker::create_new(path,std::move(config));
    if(created.error!=p03::JournalWorkerCreateError::None || !created.worker)
        report(phase,"create_failed");
    auto& worker=*created.worker;
    auto admit=[&](p03::JournalBatch value){
        if(worker.admit(std::move(value)).error!=p03::JournalAdmissionError::None)
            report(phase,"admission_failed");
    };
    const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(5);

    if(scenario=="admission_only"){
        admit(batch(1,1,0));
        report(phase,"admission_only");
    }
    if(scenario=="queued_residue"){
        admit(batch(1,1,0));
        admit(batch(2,2,1));
        admit(batch(3,3,2));
        Sleep(INFINITE);
    }
    if(scenario=="partial_record" || scenario=="partial_trailer" ||
       scenario=="batch_written_no_sync" || scenario=="synced_before_publish"){
        admit(batch(1,1,0));
        Sleep(INFINITE);
    }
    if(scenario=="durable_published_no_ack" || scenario=="acked_then_crash"){
        admit(batch(1,1,0));
        if(!worker.wait_for_processed(1,deadline))report(phase,"processed_timeout");
        const auto snapshot=worker.snapshot();
        if(snapshot.durable!=1U)report(phase,"durable_not_published");
        if(scenario=="durable_published_no_ack"){
            if(snapshot.acknowledged_sequence!=0U)report(phase,"ack_not_zero");
            report(phase,"durable_published_no_ack");
        }
        const auto writes=io->writes;
        const auto flushes=io->flushes;
        const p03::JournalDurabilityAcknowledgement acknowledgement{identity(),{1},{1}};
        const auto acknowledged=worker.acknowledge(acknowledgement);
        if(acknowledged.status!=p03::JournalAckStatus::Accepted ||
           acknowledged.acknowledged_sequence!=1U)report(phase,"ack_failed");
        if(io->writes!=writes || io->flushes!=flushes)report(phase,"ack_io");
        report(phase,"acked_then_crash");
    }
    report(phase,"unknown");
    return 0;
}
