#ifdef _MSC_VER
#define _CRT_SECURE_NO_WARNINGS
#endif
#include "p03/journal_worker.hpp"
#include <cstdio>
#include <cstdlib>
#include <exception>
#include <span>
#include <stdexcept>
#include <string_view>
#include <vector>

namespace {
const char* marker_path=nullptr;
void p03_terminate_handler() noexcept {
    if(marker_path){
        if(auto* file=std::fopen(marker_path,"wb")){
            std::fputs("P03_JOURNAL_WORKER_TERMINATE\n",file);
            std::fclose(file);
        }
    }
    std::_Exit(42);
}
struct FakeIo final : p03::detail::JournalFileIo {
    int handle{};
    bool fail_batch_write{};
    std::size_t writes{};
    p03::detail::JournalIoCreate create_new(const std::filesystem::path&,std::uint32_t& os_error) override {
        os_error=0;
        return {&handle,p03::JournalFileError::None,0};
    }
    bool write(void*,std::span<const std::byte> data,std::size_t& written,std::uint32_t& os_error) override {
        ++writes;
        if(fail_batch_write && writes>1){written=0;os_error=5;return false;}
        written=data.size();
        os_error=0;
        return true;
    }
    bool flush(void*,std::uint32_t& os_error) override {os_error=0;return true;}
    bool close(void*,std::uint32_t& os_error) override {os_error=0;return true;}
};
p03::JournalIdentity identity(){return {{"c3c.death.journal"},{1}};}
p03::JournalFileHeader header(){return {{"c3c.death.journal"},{1},
    p03::journal_max_record_payload,p03::journal_max_batch_bytes};}
p03::JournalBatch batch(){
    p03::JournalBatch value;value.writer=identity();value.batch={1};value.previous_last={0};
    value.records.push_back({p03::JournalRecordType::TxInput,1,{1},
        std::vector<std::byte>(4,std::byte{1})});
    return value;
}
int run(bool unobserved){
    auto io=std::make_shared<FakeIo>();
    io->fail_batch_write=unobserved;
    p03::JournalWorkerConfig config;
    config.admission={header(),identity(),2,1U<<20,1U<<20};
    config.io=io;
    auto created=p03::JournalWorker::create_new("fake.journal",std::move(config));
    if(created.error!=p03::JournalWorkerCreateError::None || !created.worker)return 20;
    auto& worker=*created.worker;
    if(worker.admit(batch()).error!=p03::JournalAdmissionError::None)return 21;
    const bool processed=worker.wait_for_processed(1,std::chrono::steady_clock::now()+std::chrono::seconds(5));
    if(!unobserved){
        if(!processed)return 22;
        const auto stopped=worker.stop();
        return stopped.ok?0:23;
    }
    return processed?24:0;
}
}
int run_outer_exception(){
    auto io=std::make_shared<FakeIo>();
    p03::JournalWorkerConfig config;
    config.admission={header(),identity(),2,1U<<20,1U<<20};
    config.io=io;
    config.before_take_hook=[](){throw std::runtime_error("outer loop exception");};
    auto created=p03::JournalWorker::create_new("fake.journal",std::move(config));
    if(created.error!=p03::JournalWorkerCreateError::None || !created.worker)return 30;
    auto& worker=*created.worker;
    (void)worker.wait_for_processed(1,std::chrono::steady_clock::now()+std::chrono::seconds(5));
    return 0;
}
int main(int argc,char** argv){
    if(argc!=3)return 2;
    const std::string_view mode=argv[1];
    marker_path=argv[2];
    if(mode=="normal")return run(false);
    if(mode=="unobserved_outer_exception"){
        std::set_terminate(p03_terminate_handler);
        return run_outer_exception();
    }
    if(mode=="unobserved"){
        std::set_terminate(p03_terminate_handler);
        return run(true);
    }
    return 2;
}
