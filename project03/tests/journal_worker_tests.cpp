#include "test.hpp"
#include "p03/journal_worker.hpp"
#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <filesystem>
#include <fstream>
#include <latch>
#include <memory>
#include <mutex>
#include <new>
#include <span>
#include <stdexcept>
#include <thread>
#include <utility>
#include <vector>
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

using namespace p03;
namespace {
JournalIdentity identity(){return {{"c3c.test.journal"},{1}};}
JournalFileHeader header(){return {{"c3c.test.journal"},{1},journal_max_record_payload,journal_max_batch_bytes};}
JournalBatch make_batch(std::uint64_t sequence=1,std::uint64_t batch_no=1,
    std::uint64_t previous=0){
    JournalBatch batch;batch.writer=identity();batch.batch={batch_no};batch.previous_last={previous};
    batch.records.push_back({JournalRecordType::TxInput,1,{sequence},
        std::vector<std::byte>(4,std::byte{1})});
    return batch;
}
bool same_batch(const JournalBatch& a,const JournalBatch& b){
    if(a.writer!=b.writer || a.batch!=b.batch || a.previous_last!=b.previous_last ||
       a.records.size()!=b.records.size())return false;
    for(std::size_t i=0;i<a.records.size();++i){
        if(a.records[i].type!=b.records[i].type || a.records[i].sequence!=b.records[i].sequence ||
           a.records[i].payload!=b.records[i].payload)return false;
    }
    return true;
}
JournalWorkerConfig config(std::size_t capacity=8,std::shared_ptr<detail::JournalFileIo> io={}){
    JournalWorkerConfig cfg;
    cfg.admission={header(),identity(),capacity,1U<<20,1U<<20};
    cfg.io=std::move(io);
    return cfg;
}
struct TempDir {
    std::filesystem::path path;
    TempDir(){
        static std::size_t serial{};
        const auto stamp=std::chrono::steady_clock::now().time_since_epoch().count();
        path=std::filesystem::temp_directory_path()/("p03_c3c_"+std::to_string(stamp)+"_"+std::to_string(++serial));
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
struct FakeIo final : detail::JournalFileIo {
    int handle{};
    std::vector<std::byte> bytes;
    std::size_t writes{},flushes{};
    std::size_t fail_write_at{};
    std::size_t fail_flush_at{};
    bool fail_batch_write{};
    bool throw_batch_write{};
    bool fail_batch_flush{};
    bool block_batch_flush{};
    std::size_t block_flush_at{};
    bool fail_flush_after_block{};
    bool throw_flush_bad_alloc{};
    bool throw_flush_runtime{};
    bool throw_write_runtime{};
    bool zero_progress_write{};
    std::size_t max_write_chunk{};
    std::size_t partial_write_at{};
    std::size_t partial_write_bytes{};
    bool fail_next_write{};
    std::size_t block_write_at{};
    bool fail_close{};
    bool throw_close{};
    std::size_t close_calls{};
    mutable std::mutex mutex;
    std::condition_variable cv;
    bool flush_entered{};
    bool release_flush{};
    std::mutex write_mutex;
    std::condition_variable write_cv;
    bool write_entered{};
    bool release_write_block{};
    detail::JournalIoCreate create_new(const std::filesystem::path&,std::uint32_t& os_error) override {
        os_error=0;
        return {&handle,JournalFileError::None,0};
    }
    bool write(void*,std::span<const std::byte> data,std::size_t& written,std::uint32_t& os_error) override {
        ++writes;
        if(block_write_at && writes==block_write_at){
            std::unique_lock lock(write_mutex);
            write_entered=true;
            write_cv.notify_all();
            write_cv.wait(lock,[&]{return release_write_block;});
        }
        if(fail_next_write){fail_next_write=false;written=0;os_error=9;return false;}
        if(fail_write_at && writes==fail_write_at){written=0;os_error=5;return false;}
        if(throw_write_runtime && writes>1)throw std::runtime_error("injected write throw");
        if(throw_batch_write && writes>1)throw std::bad_alloc();
        if(fail_batch_write && writes>1){written=0;os_error=5;return false;}
        if(zero_progress_write && writes>1){written=0;os_error=0;return true;}
        if(partial_write_at && writes==partial_write_at){
            const auto chunk=std::min<std::size_t>(data.size(),partial_write_bytes);
            bytes.insert(bytes.end(),data.begin(),data.begin()+static_cast<std::ptrdiff_t>(chunk));
            written=chunk;
            os_error=0;
            if(chunk<data.size())fail_next_write=true;
            return true;
        }
        const auto chunk=max_write_chunk?std::min<std::size_t>(data.size(),max_write_chunk):data.size();
        bytes.insert(bytes.end(),data.begin(),data.begin()+static_cast<std::ptrdiff_t>(chunk));
        written=chunk;
        os_error=0;
        return true;
    }
    bool flush(void*,std::uint32_t& os_error) override {
        ++flushes;
        if(fail_flush_at && flushes==fail_flush_at){os_error=6;return false;}
        if(throw_flush_bad_alloc && flushes>1)throw std::bad_alloc();
        if(throw_flush_runtime && flushes>1)throw std::runtime_error("injected flush throw");
        if(block_flush_at && flushes==block_flush_at){
            std::unique_lock lock(mutex);
            flush_entered=true;
            cv.notify_all();
            cv.wait(lock,[&]{return release_flush;});
            if(fail_flush_after_block){os_error=6;return false;}
        }
        if(fail_batch_flush && flushes>1){os_error=6;return false;}
        if(block_batch_flush && flushes>1){
            std::unique_lock lock(mutex);
            flush_entered=true;
            cv.notify_all();
            cv.wait(lock,[&]{return release_flush;});
        }
        os_error=0;
        return true;
    }
    bool close(void*,std::uint32_t& os_error) override {
        ++close_calls;
        if(throw_close)throw std::runtime_error("close threw");
        if(fail_close){os_error=8;return false;}
        os_error=0;
        return true;
    }
    bool wait_for_flush(std::chrono::milliseconds timeout_ms){
        std::unique_lock lock(mutex);
        return cv.wait_for(lock,timeout_ms,[&]{return flush_entered;});
    }
    void release(){
        std::lock_guard lock(mutex);
        release_flush=true;
        cv.notify_all();
    }
    bool wait_for_write(std::chrono::milliseconds timeout_ms){
        std::unique_lock lock(write_mutex);
        return write_cv.wait_for(lock,timeout_ms,[&]{return write_entered;});
    }
    void release_write(){
        std::lock_guard lock(write_mutex);
        release_write_block=true;
        write_cv.notify_all();
    }
};
// Real Win32 I/O with call counters. Same Win32 calls as production
// Win32JournalFileIo, so ACK zero-I/O is measured on the real path.
struct Win32CountingIo final : detail::JournalFileIo {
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
// Real Win32 I/O with deterministic failure injection at explicit call boundaries.
// Injected os_error sentinels are distinct from real GetLastError values.
struct Win32FaultIo final : detail::JournalFileIo {
    static constexpr std::uint32_t injected_write_error=0xE2E20001U;
    static constexpr std::uint32_t injected_flush_error=0xE2E20002U;
    static constexpr std::uint32_t injected_close_error=0xE2E20003U;
    HANDLE handle{INVALID_HANDLE_VALUE};
    std::size_t writes{},flushes{},closes{};
    std::size_t fail_write_at{},fail_flush_at{};
    bool fail_close{};
    bool throw_close{};
    ~Win32FaultIo(){force_close();}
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
        if(fail_write_at && writes==fail_write_at){written=0;os_error=injected_write_error;return false;}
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
        if(fail_flush_at && flushes==fail_flush_at){os_error=injected_flush_error;return false;}
        if(!FlushFileBuffers(handle)){
            os_error=static_cast<std::uint32_t>(GetLastError());
            return false;
        }
        os_error=0;
        return true;
    }
    bool close(void*,std::uint32_t& os_error) override {
        ++closes;
        if(throw_close){os_error=injected_close_error;throw std::runtime_error("injected close throw");}
        if(fail_close){os_error=injected_close_error;return false;}
        if(handle==INVALID_HANDLE_VALUE){os_error=0;return true;}
        const bool ok=CloseHandle(handle)!=FALSE;
        os_error=ok?0:static_cast<std::uint32_t>(GetLastError());
        handle=INVALID_HANDLE_VALUE;
        return ok;
    }
    void force_close(){
        if(handle!=INVALID_HANDLE_VALUE){
            CloseHandle(handle);
            handle=INVALID_HANDLE_VALUE;
        }
    }
};
// In-memory sync sink to drive the C2 JournalWriter for differential ACK tests.
struct DiffSyncSink final : JournalSyncSink {
    std::vector<std::byte> bytes;
    std::size_t syncs{};
    bool fail_sync{};
    JournalWriteResult write(std::span<const std::byte> data) override {
        bytes.insert(bytes.end(),data.begin(),data.end());
        return {data.size(),0,false};
    }
    JournalSyncResult sync() override {
        ++syncs;
        if(fail_sync)return {false,7};
        return {true,0};
    }
    bool ready() const noexcept override {return true;}
};
struct WorkerStopGuard {
    JournalWorker* worker{};
    ~WorkerStopGuard(){if(worker)(void)worker->stop();}
};
// Bounded predicate wait; no fixed-duration synchronization assumption.
template<class Predicate>
bool wait_for_snapshot(JournalWorker& worker,Predicate predicate,std::chrono::milliseconds timeout){
    const auto deadline=std::chrono::steady_clock::now()+timeout;
    for(;;){
        if(predicate(worker.snapshot()))return true;
        if(std::chrono::steady_clock::now()>=deadline)return false;
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
}
std::unique_ptr<JournalWorker> make_worker(const std::filesystem::path& path,JournalWorkerConfig cfg){
    auto created=JournalWorker::create_new(path,std::move(cfg));
    CHECK_EQ(created.error,JournalWorkerCreateError::None);
    CHECK_EQ(created.file_error,JournalFileError::None);
    CHECK(created.worker);
    return std::move(created.worker);
}
JournalBatch make_two_record_batch(std::uint64_t batch_no=1,std::uint64_t previous=0){
    JournalBatch batch;batch.writer=identity();batch.batch={batch_no};batch.previous_last={previous};
    batch.records.push_back({JournalRecordType::TxInput,1,{previous+1},
        std::vector<std::byte>(4,std::byte{1})});
    batch.records.push_back({JournalRecordType::TxInput,1,{previous+2},
        std::vector<std::byte>(4,std::byte{1})});
    return batch;
}
JournalDurabilityAcknowledgement ack(std::uint64_t batch,std::uint64_t sequence,
    JournalIdentity writer=identity()){
    return {writer,JournalBatchNumber{batch},JournalSequence{sequence}};
}
// Deterministic two-way rendezvous used instead of sleeps.
struct Gate {
    std::mutex mutex;
    std::condition_variable cv;
    bool entered{};
    bool released{};
    bool wait_enter(std::chrono::milliseconds timeout){
        std::unique_lock lock(mutex);
        return cv.wait_for(lock,timeout,[&]{return entered;});
    }
    void block(){
        std::unique_lock lock(mutex);
        entered=true;
        cv.notify_all();
        cv.wait(lock,[&]{return released;});
    }
    void release(){
        std::lock_guard lock(mutex);
        released=true;
        cv.notify_all();
    }
};
// Deterministic stand-in for a Boundary copy that throws during publish prepare.
struct PrepareFailure {
    std::atomic<int> calls{0};
    std::atomic<int> throw_on{0};
    void operator()(unsigned){
        if(++calls==throw_on.load())throw std::bad_alloc();
    }
};
// Ensures a blocked worker is released even if an in-block assertion throws.
struct GateReleaser { std::shared_ptr<Gate> gate; ~GateReleaser(){if(gate)gate->release();} };
struct FlushReleaser { std::shared_ptr<FakeIo> io; ~FlushReleaser(){if(io)io->release();} };
struct WriteReleaser { std::shared_ptr<FakeIo> io; ~WriteReleaser(){if(io)io->release_write();} };
// Blocks the worker after it takes one item, so a bounded burst can fill the queue.
struct BurstGate {
    std::mutex mutex;
    std::condition_variable cv;
    bool block{};
    bool entered{};
    void enable(){ std::lock_guard lock(mutex); block=true; entered=false; }
    bool wait_entered(std::chrono::milliseconds timeout_ms){
        std::unique_lock lock(mutex);
        return cv.wait_for(lock,timeout_ms,[&]{return entered;});
    }
    void enter(){
        std::unique_lock lock(mutex);
        entered=true;
        cv.notify_all();
        cv.wait(lock,[&]{return !block;});
    }
    void release(){ std::lock_guard lock(mutex); block=false; cv.notify_all(); }
};
struct BurstReleaser { std::shared_ptr<BurstGate> gate; ~BurstReleaser(){if(gate)gate->release();} };
void check_snapshot_consistent(const JournalWorkerSnapshot& s){
    CHECK_EQ(s.admitted_sequence,s.admission.produced_sequence);
    CHECK(s.acknowledged_sequence<=s.durable);
    CHECK(s.durable<=s.written);
    CHECK(s.written<=s.writer_produced);
    CHECK(s.writer_produced<=s.admitted_sequence);
    if(s.last_written){
        CHECK(s.last_written->writer==identity());
        CHECK_EQ(s.last_written->last.value,s.written);
    }else CHECK_EQ(s.written,std::uint64_t{0});
    if(s.last_durable){
        CHECK(s.last_durable->writer==identity());
        CHECK_EQ(s.last_durable->last.value,s.durable);
    }else CHECK_EQ(s.durable,std::uint64_t{0});
    if(s.last_acknowledged)CHECK_EQ(s.last_acknowledged->last.value,s.acknowledged_sequence);
    else CHECK_EQ(s.acknowledged_sequence,std::uint64_t{0});
}
void run_prepare_failure_case(int throw_on){
    auto io=std::make_shared<FakeIo>();
    auto failure=std::make_shared<PrepareFailure>();
    failure->throw_on.store(throw_on);
    auto gate=std::make_shared<Gate>();
    auto cfg=config(4,io);
    cfg.after_take_hook=[gate]{gate->block();};
    cfg.publish_prepare_hook=[failure](unsigned i){(*failure)(i);};
    auto worker=make_worker("fake.journal",std::move(cfg));
    WorkerStopGuard guard{worker.get()};
    CHECK_EQ(worker->admit(make_batch(1,1,0)).error,JournalAdmissionError::None);
    const bool entered=gate->wait_enter(std::chrono::milliseconds(5000));
    const auto version_before=worker->snapshot().snapshot_version;
    gate->release();
    CHECK(entered);
    CHECK(!worker->wait_for_processed(1,std::chrono::steady_clock::now()+std::chrono::seconds(5)));
    const auto snapshot=worker->snapshot();
    CHECK_EQ(snapshot.state,JournalWorkerState::Faulted);
    CHECK(snapshot.fault);
    check_snapshot_consistent(snapshot);
    const bool append_only=throw_on<=2;
    CHECK_EQ(snapshot.written,append_only?std::uint64_t{0}:std::uint64_t{1});
    CHECK_EQ(snapshot.writer_produced,append_only?std::uint64_t{0}:std::uint64_t{1});
    CHECK_EQ(snapshot.durable,std::uint64_t{0});
    CHECK_EQ(snapshot.acknowledged_sequence,std::uint64_t{0});
    CHECK(!snapshot.last_acknowledged);
    CHECK(!snapshot.last_durable);
    if(append_only){
        CHECK(!snapshot.last_written);
    }else{
        CHECK(snapshot.last_written);
        if(snapshot.last_written)CHECK_EQ(snapshot.last_written->batch.value,std::uint64_t{1});
    }
    CHECK_EQ(snapshot.snapshot_version,version_before+(append_only?std::uint64_t{1}:std::uint64_t{2}));
    CHECK_EQ(worker->acknowledge(ack(1,1)).status,JournalAckStatus::NotDurable);
    CHECK_EQ(worker->snapshot().acknowledged_sequence,std::uint64_t{0});
    const auto rejected=worker->admit(make_batch(2,2,1));
    CHECK(rejected.error==JournalAdmissionError::Stopped || rejected.error==JournalAdmissionError::Poisoned);
    CHECK(!rejected.accepted);
    CHECK(!rejected.boundary_consumed);
    CHECK_EQ(worker->snapshot().admission.produced_sequence,std::uint64_t{1});
    const auto stopped=worker->stop();
    CHECK(!stopped.ok);
    CHECK(stopped.exception);
    bool bad_alloc_caught=false;
    if(stopped.exception){
        try{std::rethrow_exception(stopped.exception);}catch(const std::bad_alloc&){bad_alloc_caught=true;}catch(...){}
    }
    CHECK(bad_alloc_caught);
}
}
TEST_CASE(JOURNAL_WORKER_single_batch_real_file_write_sync){
    TempDir temp;
    const auto path=temp.path/"single.journal";
    const auto encoded=encode_journal_batch(make_batch(),header());
    {
        auto worker=make_worker(path,config());
        const auto admitted=worker->admit(make_batch());
        CHECK_EQ(admitted.error,JournalAdmissionError::None);
        CHECK(worker->wait_for_processed(1,std::chrono::steady_clock::now()+std::chrono::seconds(5)));
        const auto snapshot=worker->snapshot();
        CHECK_EQ(snapshot.state,JournalWorkerState::Running);
        CHECK_EQ(snapshot.admission.produced_sequence,1U);
        CHECK_EQ(snapshot.writer_produced,1U);
        CHECK_EQ(snapshot.written,1U);
        CHECK_EQ(snapshot.durable,1U);
        CHECK_EQ(snapshot.processed_batches,1U);
        CHECK_EQ(snapshot.max_in_flight,1U);
        CHECK_EQ(snapshot.admission.in_flight_batches,0U);
        const auto stopped=worker->shutdown_for_test();
        CHECK(stopped.ok);
        CHECK_EQ(stopped.snapshot.state,JournalWorkerState::Stopped);
    }
    const auto bytes=read_all(path);
    CHECK_EQ(bytes.size(),journal_file_header_size+encoded.bytes.size());
    const auto decoded=decode_journal_batch(std::span<const std::byte>(bytes).subspan(journal_file_header_size),header());
    CHECK_EQ(decoded.error,JournalFormatError::None);
    CHECK_EQ(decoded.boundary.batch.value,1U);
}
TEST_CASE(JOURNAL_WORKER_multiple_batches_strict_order){
    TempDir temp;
    const auto path=temp.path/"multi.journal";
    const auto a=encode_journal_batch(make_batch(1,1,0),header());
    const auto b=encode_journal_batch(make_batch(2,2,1),header());
    const auto c=encode_journal_batch(make_batch(3,3,2),header());
    {
        auto worker=make_worker(path,config());
        CHECK_EQ(worker->admit(make_batch(1,1,0)).error,JournalAdmissionError::None);
        CHECK_EQ(worker->admit(make_batch(2,2,1)).error,JournalAdmissionError::None);
        CHECK_EQ(worker->admit(make_batch(3,3,2)).error,JournalAdmissionError::None);
        CHECK(worker->wait_for_processed(3,std::chrono::steady_clock::now()+std::chrono::seconds(5)));
        const auto snapshot=worker->snapshot();
        CHECK_EQ(snapshot.written,3U);
        CHECK_EQ(snapshot.durable,3U);
        CHECK_EQ(snapshot.max_in_flight,1U);
        CHECK(worker->shutdown_for_test().ok);
    }
    const auto bytes=read_all(path);
    auto offset=journal_file_header_size;
    const auto view=std::span<const std::byte>(bytes);
    const auto da=decode_journal_batch(view.subspan(offset),header());
    CHECK_EQ(da.error,JournalFormatError::None);
    CHECK_EQ(da.boundary.batch.value,1U);
    offset+=da.consumed;
    const auto db=decode_journal_batch(view.subspan(offset),header());
    CHECK_EQ(db.error,JournalFormatError::None);
    CHECK_EQ(db.boundary.batch.value,2U);
    offset+=db.consumed;
    const auto dc=decode_journal_batch(view.subspan(offset),header());
    CHECK_EQ(dc.error,JournalFormatError::None);
    CHECK_EQ(dc.boundary.batch.value,3U);
    offset+=dc.consumed;
    CHECK_EQ(offset,bytes.size());
    CHECK_EQ(bytes.size(),journal_file_header_size+a.bytes.size()+b.bytes.size()+c.bytes.size());
}
TEST_CASE(JOURNAL_WORKER_written_published_before_sync_durable){
    auto io=std::make_shared<FakeIo>();
    io->block_batch_flush=true;
    auto worker=make_worker("fake.journal",config(4,io));
    CHECK_EQ(worker->admit(make_batch()).error,JournalAdmissionError::None);
    CHECK(io->wait_for_flush(std::chrono::milliseconds(5000)));
    const auto before=worker->snapshot();
    CHECK_EQ(before.admission.produced_sequence,1U);
    CHECK_EQ(before.admitted_sequence,1U);
    CHECK_EQ(before.writer_produced,1U);
    CHECK_EQ(before.written,1U);
    CHECK_EQ(before.durable,0U);
    CHECK_EQ(before.processed_batches,0U);
    CHECK_EQ(before.admission.in_flight_batches,1U);
    CHECK(before.last_written);
    if(before.last_written){
        CHECK(before.last_written->writer==identity());
        CHECK_EQ(before.last_written->batch.value,1U);
        CHECK_EQ(before.last_written->first.value,1U);
        CHECK_EQ(before.last_written->last.value,1U);
        CHECK_EQ(before.last_written->previous_last.value,0U);
    }
    CHECK(!before.last_durable);
    CHECK(!before.last_acknowledged);
    CHECK_EQ(before.acknowledged_sequence,0U);
    io->release();
    CHECK(worker->wait_for_processed(1,std::chrono::steady_clock::now()+std::chrono::seconds(5)));
    const auto after=worker->snapshot();
    CHECK_EQ(after.durable,1U);
    CHECK_EQ(after.processed_batches,1U);
    CHECK(after.last_durable);
    if(after.last_durable){
        CHECK(after.last_durable->writer==identity());
        CHECK_EQ(after.last_durable->batch.value,1U);
        CHECK_EQ(after.last_durable->last.value,1U);
    }
    CHECK(after.last_written && after.last_durable);
    if(after.last_written && after.last_durable)
        CHECK(after.last_written->batch==after.last_durable->batch);
    CHECK(worker->shutdown_for_test().ok);
}
TEST_CASE(JOURNAL_WORKER_queue_full_is_not_bypassed){
    auto io=std::make_shared<FakeIo>();
    io->block_batch_flush=true;
    auto worker=make_worker("fake.journal",config(1,io));
    CHECK_EQ(worker->admit(make_batch(1,1,0)).error,JournalAdmissionError::None);
    CHECK(io->wait_for_flush(std::chrono::milliseconds(5000)));
    CHECK_EQ(worker->admit(make_batch(2,2,1)).error,JournalAdmissionError::None);
    const auto full=worker->admit(make_batch(3,3,2));
    CHECK_EQ(full.error,JournalAdmissionError::QueueFull);
    CHECK(full.rejected);
    CHECK_EQ(worker->snapshot().admission.produced_sequence,2U);
    io->release();
    CHECK(worker->wait_for_processed(2,std::chrono::steady_clock::now()+std::chrono::seconds(5)));
    CHECK(worker->shutdown_for_test().ok);
    CHECK_EQ(worker->snapshot().written,2U);
}
TEST_CASE(JOURNAL_WORKER_write_failure_is_fail_closed){
    auto io=std::make_shared<FakeIo>();
    io->fail_batch_write=true;
    auto worker=make_worker("fake.journal",config(2,io));
    CHECK_EQ(worker->admit(make_batch()).error,JournalAdmissionError::None);
    const auto stopped=worker->stop();
    CHECK(!stopped.ok);
    const auto snapshot=stopped.snapshot;
    CHECK_EQ(snapshot.state,JournalWorkerState::Faulted);
    CHECK(snapshot.fault);
    CHECK_EQ(snapshot.written,0U);
    CHECK_EQ(snapshot.durable,0U);
    CHECK_EQ(snapshot.processed_batches,0U);
    CHECK_EQ(snapshot.admission.in_flight_batches,0U);
}
TEST_CASE(JOURNAL_WORKER_flush_failure_does_not_publish_durable){
    auto io=std::make_shared<FakeIo>();
    io->fail_batch_flush=true;
    auto worker=make_worker("fake.journal",config(2,io));
    CHECK_EQ(worker->admit(make_batch()).error,JournalAdmissionError::None);
    const auto stopped=worker->stop();
    CHECK(!stopped.ok);
    const auto snapshot=stopped.snapshot;
    CHECK_EQ(snapshot.state,JournalWorkerState::Faulted);
    CHECK(snapshot.fault);
    CHECK_EQ(snapshot.written,1U);
    CHECK_EQ(snapshot.durable,0U);
    CHECK_EQ(snapshot.processed_batches,0U);
}
TEST_CASE(JOURNAL_WORKER_bad_alloc_is_fail_closed){
    auto io=std::make_shared<FakeIo>();
    io->throw_batch_write=true;
    auto worker=make_worker("fake.journal",config(2,io));
    CHECK_EQ(worker->admit(make_batch()).error,JournalAdmissionError::None);
    const auto stopped=worker->stop();
    CHECK(!stopped.ok);
    const auto snapshot=stopped.snapshot;
    CHECK_EQ(snapshot.state,JournalWorkerState::Faulted);
    CHECK_EQ(snapshot.written,0U);
    CHECK_EQ(snapshot.durable,0U);
}
TEST_CASE(JOURNAL_WORKER_stop_empty_and_repeat){
    auto io=std::make_shared<FakeIo>();
    auto worker=make_worker("fake.journal",config(2,io));
    const auto first=worker->stop();
    CHECK(first.ok);
    CHECK(first.joined);
    CHECK(first.closed);
    CHECK_EQ(first.close_result.error,JournalFileError::None);
    CHECK_EQ(first.snapshot.state,JournalWorkerState::Stopped);
    CHECK_EQ(first.snapshot.processed_batches,0U);
    const auto second=worker->stop();
    CHECK(second.ok);
    CHECK_EQ(io->close_calls,1U);
}
TEST_CASE(JOURNAL_WORKER_stop_for_timeout_then_join){
    auto io=std::make_shared<FakeIo>();
    io->block_batch_flush=true;
    auto worker=make_worker("fake.journal",config(2,io));
    CHECK_EQ(worker->admit(make_batch()).error,JournalAdmissionError::None);
    CHECK(io->wait_for_flush(std::chrono::milliseconds(5000)));
    const auto timed=worker->stop_for(std::chrono::steady_clock::now()+std::chrono::milliseconds(50));
    CHECK(timed.timed_out);
    CHECK(!timed.joined);
    CHECK(!timed.closed);
    CHECK(!timed.ok);
    CHECK_EQ(io->close_calls,0U);
    io->release();
    const auto done=worker->stop();
    CHECK(done.ok);
    CHECK(done.joined);
    CHECK(done.closed);
    CHECK_EQ(done.snapshot.processed_batches,1U);
    CHECK_EQ(io->close_calls,1U);
}
TEST_CASE(JOURNAL_WORKER_close_failure_is_reported){
    auto io=std::make_shared<FakeIo>();
    io->fail_close=true;
    auto worker=make_worker("fake.journal",config(2,io));
    const auto result=worker->stop();
    CHECK(!result.ok);
    CHECK(result.joined);
    CHECK(!result.closed);
    CHECK_EQ(result.close_result.error,JournalFileError::CloseFailed);
    CHECK_EQ(result.snapshot.state,JournalWorkerState::Faulted);
    CHECK_EQ(io->close_calls,1U);
    const auto again=worker->stop();
    CHECK(!again.ok);
    CHECK_EQ(io->close_calls,1U);
}
TEST_CASE(JOURNAL_WORKER_close_unknown_is_reported){
    auto io=std::make_shared<FakeIo>();
    io->throw_close=true;
    auto worker=make_worker("fake.journal",config(2,io));
    const auto result=worker->stop();
    CHECK(!result.ok);
    CHECK(result.joined);
    CHECK(!result.closed);
    CHECK_EQ(result.close_result.error,JournalFileError::CloseUnknown);
    CHECK_EQ(result.snapshot.state,JournalWorkerState::Faulted);
    CHECK_EQ(io->close_calls,1U);
}
TEST_CASE(JOURNAL_WORKER_final_sync_is_noop_after_per_batch_sync){
    auto io=std::make_shared<FakeIo>();
    auto worker=make_worker("fake.journal",config(2,io));
    CHECK_EQ(worker->admit(make_batch()).error,JournalAdmissionError::None);
    CHECK(worker->wait_for_processed(1,std::chrono::steady_clock::now()+std::chrono::seconds(5)));
    const auto flushes=io->flushes;
    const auto result=worker->stop();
    CHECK(result.ok);
    CHECK_EQ(io->flushes,flushes);
}
TEST_CASE(JOURNAL_WORKER_admission_stop_latch_interleaving){
    auto io=std::make_shared<FakeIo>();
    auto worker=make_worker("fake.journal",config(2,io));
    std::latch gate{2};
    JournalAdmissionError error=JournalAdmissionError::InternalFailure;
    std::thread producer([&]{
        gate.arrive_and_wait();
        error=worker->admit(make_batch()).error;
    });
    gate.arrive_and_wait();
    const auto stopped=worker->stop();
    producer.join();
    CHECK(error==JournalAdmissionError::None || error==JournalAdmissionError::Stopped);
    CHECK(stopped.ok);
    if(error==JournalAdmissionError::None)CHECK_EQ(stopped.snapshot.processed_batches,1U);
    else CHECK_EQ(stopped.snapshot.processed_batches,0U);
}
TEST_CASE(JOURNAL_WORKER_unexpected_exception_is_observed){
    auto io=std::make_shared<FakeIo>();
    auto cfg=config(2,io);
    cfg.after_take_hook=[](){throw std::runtime_error("worker boom");};
    auto worker=make_worker("fake.journal",std::move(cfg));
    CHECK_EQ(worker->admit(make_batch()).error,JournalAdmissionError::None);
    const auto result=worker->stop();
    CHECK(!result.ok);
    CHECK(result.exception);
    const auto& snapshot=result.snapshot;
    CHECK_EQ(snapshot.state,JournalWorkerState::Faulted);
    CHECK_EQ(snapshot.written,0U);
    CHECK_EQ(snapshot.durable,0U);
}
TEST_CASE(JOURNAL_WORKER_outer_loop_exception_closes_admission){
    auto io=std::make_shared<FakeIo>();
    auto cfg=config(2,io);
    cfg.before_take_hook=[](){throw std::runtime_error("outer loop boom");};
    auto worker=make_worker("fake.journal",std::move(cfg));
    CHECK(!worker->wait_for_processed(1,std::chrono::steady_clock::now()+std::chrono::seconds(5)));
    auto snapshot=worker->snapshot();
    CHECK_EQ(snapshot.state,JournalWorkerState::Faulted);
    CHECK(snapshot.fault);
    const auto rejected=worker->admit(make_batch());
    CHECK(rejected.error==JournalAdmissionError::Stopped ||
          rejected.error==JournalAdmissionError::Poisoned);
    CHECK(!rejected.accepted);
    CHECK(!rejected.boundary_consumed);
    CHECK(rejected.rejected);
    if(rejected.rejected)CHECK(same_batch(rejected.rejected->batch,make_batch()));
    snapshot=worker->snapshot();
    CHECK_EQ(snapshot.admission.produced_sequence,0U);
    CHECK_EQ(snapshot.written,0U);
    CHECK_EQ(snapshot.durable,0U);
    const auto result=worker->stop();
    CHECK(!result.ok);
    CHECK(result.exception);
}

TEST_CASE(JOURNAL_WORKER_fault_hook_admission_window_is_closed){
    struct Probe { JournalAdmissionResult result; };
    auto probe=std::make_shared<Probe>();
    auto io=std::make_shared<FakeIo>();
    auto cfg=config(2,io);
    cfg.before_take_hook=[](){throw std::runtime_error("fault hook trigger");};
    cfg.fault_hook=[probe](JournalWorker& worker){
        probe->result=worker.admit(make_batch());
    };
    auto worker=make_worker("fake.journal",std::move(cfg));
    WorkerStopGuard guard{worker.get()};
    const auto stopped=worker->stop();
    CHECK(!stopped.ok);
    CHECK(stopped.exception);
    CHECK(probe->result.error==JournalAdmissionError::Stopped ||
          probe->result.error==JournalAdmissionError::Poisoned);
    CHECK(!probe->result.accepted);
    CHECK(!probe->result.boundary_consumed);
    CHECK(probe->result.rejected);
    if(probe->result.rejected)CHECK(same_batch(probe->result.rejected->batch,make_batch()));
    const auto snapshot=stopped.snapshot;
    CHECK_EQ(snapshot.admission.produced_sequence,0U);
    CHECK_EQ(snapshot.written,0U);
    CHECK_EQ(snapshot.durable,0U);
}

TEST_CASE(JOURNAL_WORKER_d2_initial_snapshot){
    auto io=std::make_shared<FakeIo>();
    auto worker=make_worker("fake.journal",config(2,io));
    WorkerStopGuard guard{worker.get()};
    const auto snapshot=worker->snapshot();
    CHECK_EQ(snapshot.state,JournalWorkerState::Running);
    CHECK(snapshot.identity==identity());
    CHECK_EQ(snapshot.snapshot_version,0U);
    CHECK_EQ(snapshot.admitted_sequence,0U);
    CHECK_EQ(snapshot.writer_produced,0U);
    CHECK_EQ(snapshot.written,0U);
    CHECK_EQ(snapshot.durable,0U);
    CHECK_EQ(snapshot.acknowledged_sequence,0U);
    CHECK(!snapshot.last_written);
    CHECK(!snapshot.last_durable);
    CHECK(!snapshot.last_acknowledged);
}
TEST_CASE(JOURNAL_WORKER_d2_admit_advances_only_admitted){
    auto io=std::make_shared<FakeIo>();
    auto gate=std::make_shared<Gate>();
    auto cfg=config(4,io);
    cfg.after_take_hook=[gate]{gate->block();};
    auto worker=make_worker("fake.journal",std::move(cfg));
    WorkerStopGuard guard{worker.get()};
    CHECK_EQ(worker->admit(make_batch()).error,JournalAdmissionError::None);
    CHECK(gate->wait_enter(std::chrono::milliseconds(5000)));
    const auto snapshot=worker->snapshot();
    CHECK_EQ(snapshot.admitted_sequence,1U);
    CHECK_EQ(snapshot.admission.produced_sequence,1U);
    CHECK_EQ(snapshot.writer_produced,0U);
    CHECK_EQ(snapshot.written,0U);
    CHECK_EQ(snapshot.durable,0U);
    CHECK(!snapshot.last_written);
    CHECK(!snapshot.last_durable);
    CHECK_EQ(worker->acknowledge(ack(1,1)).status,JournalAckStatus::NotDurable);
    gate->release();
    CHECK(worker->wait_for_processed(1,std::chrono::steady_clock::now()+std::chrono::seconds(5)));
}
TEST_CASE(JOURNAL_WORKER_d2_ack_classification){
    auto io=std::make_shared<FakeIo>();
    auto worker=make_worker("fake.journal",config(4,io));
    WorkerStopGuard guard{worker.get()};
    CHECK_EQ(worker->admit(make_batch(1,1,0)).error,JournalAdmissionError::None);
    CHECK_EQ(worker->admit(make_batch(2,2,1)).error,JournalAdmissionError::None);
    CHECK(worker->wait_for_processed(2,std::chrono::steady_clock::now()+std::chrono::seconds(5)));
    const auto ready=worker->snapshot();
    CHECK_EQ(ready.durable,2U);
    CHECK(ready.last_durable);
    CHECK_EQ(ready.acknowledged_sequence,0U);
    CHECK(!ready.last_acknowledged);
    CHECK_EQ(ready.admitted_sequence,ready.admission.produced_sequence);
    CHECK_EQ(worker->acknowledge(ack(2,2,{{"other.journal"},{1}})).status,
        JournalAckStatus::WrongIdentity);
    CHECK_EQ(worker->acknowledge(ack(2,2,{{"c3c.test.journal"},{2}})).status,
        JournalAckStatus::WrongEpoch);
    CHECK_EQ(worker->acknowledge(ack(0,0)).status,JournalAckStatus::InvalidBoundary);
    CHECK_EQ(worker->acknowledge(ack(3,3)).status,JournalAckStatus::FutureBoundary);
    CHECK_EQ(worker->acknowledge(ack(2,1)).status,JournalAckStatus::InvalidBoundary);
    CHECK_EQ(worker->acknowledge(ack(1,1)).status,JournalAckStatus::Stale);
    CHECK_EQ(worker->snapshot().acknowledged_sequence,0U);
    const auto accepted=worker->acknowledge(ack(2,2));
    CHECK_EQ(accepted.status,JournalAckStatus::Accepted);
    CHECK_EQ(accepted.acknowledged_sequence,2U);
    const auto after=worker->snapshot();
    CHECK_EQ(after.acknowledged_sequence,2U);
    CHECK(after.last_acknowledged);
    if(after.last_acknowledged){
        CHECK(after.last_acknowledged->writer==identity());
        CHECK_EQ(after.last_acknowledged->batch.value,2U);
        CHECK_EQ(after.last_acknowledged->last.value,2U);
    }
    CHECK_EQ(worker->acknowledge(ack(2,2)).status,JournalAckStatus::Duplicate);
    CHECK_EQ(worker->snapshot().acknowledged_sequence,2U);
}
TEST_CASE(JOURNAL_WORKER_d2_multi_record_boundary){
    auto io=std::make_shared<FakeIo>();
    auto worker=make_worker("fake.journal",config(4,io));
    WorkerStopGuard guard{worker.get()};
    CHECK_EQ(worker->admit(make_two_record_batch(1,0)).error,JournalAdmissionError::None);
    CHECK(worker->wait_for_processed(1,std::chrono::steady_clock::now()+std::chrono::seconds(5)));
    const auto snapshot=worker->snapshot();
    CHECK_EQ(snapshot.admitted_sequence,2U);
    CHECK_EQ(snapshot.written,2U);
    CHECK_EQ(snapshot.durable,2U);
    CHECK(snapshot.last_written);
    CHECK(snapshot.last_durable);
    if(snapshot.last_written){
        CHECK(snapshot.last_written->writer==identity());
        CHECK_EQ(snapshot.last_written->batch.value,1U);
        CHECK_EQ(snapshot.last_written->first.value,1U);
        CHECK_EQ(snapshot.last_written->last.value,2U);
        CHECK_EQ(snapshot.last_written->previous_last.value,0U);
    }
    if(snapshot.last_written && snapshot.last_durable)
        CHECK_EQ(snapshot.last_durable->last.value,snapshot.last_written->last.value);
    CHECK_EQ(worker->acknowledge(ack(1,1)).status,JournalAckStatus::InvalidBoundary);
    CHECK_EQ(worker->acknowledge(ack(1,2)).status,JournalAckStatus::Accepted);
}
TEST_CASE(JOURNAL_WORKER_d2_ack_follows_published_durable_window){
    auto io=std::make_shared<FakeIo>();
    auto gate=std::make_shared<Gate>();
    auto cfg=config(4,io);
    cfg.before_durable_publish_hook=[gate]{gate->block();};
    auto worker=make_worker("fake.journal",std::move(cfg));
    WorkerStopGuard guard{worker.get()};
    CHECK_EQ(worker->admit(make_batch(1,1,0)).error,JournalAdmissionError::None);
    CHECK(gate->wait_enter(std::chrono::milliseconds(5000)));
    const auto during=worker->snapshot();
    CHECK_EQ(during.admitted_sequence,1U);
    CHECK_EQ(during.written,1U);
    CHECK_EQ(during.durable,0U);
    CHECK(during.last_written);
    CHECK(!during.last_durable);
    CHECK_EQ(worker->acknowledge(ack(1,1)).status,JournalAckStatus::NotDurable);
    gate->release();
    CHECK(worker->wait_for_processed(1,std::chrono::steady_clock::now()+std::chrono::seconds(5)));
    const auto after=worker->snapshot();
    CHECK_EQ(after.durable,1U);
    CHECK(after.last_durable);
    CHECK_EQ(worker->acknowledge(ack(1,1)).status,JournalAckStatus::Accepted);
}
TEST_CASE(JOURNAL_WORKER_d2_ack_after_fault_uses_published_durable){
    auto io=std::make_shared<FakeIo>();
    auto worker=make_worker("fake.journal",config(4,io));
    WorkerStopGuard guard{worker.get()};
    CHECK_EQ(worker->admit(make_batch(1,1,0)).error,JournalAdmissionError::None);
    CHECK(worker->wait_for_processed(1,std::chrono::steady_clock::now()+std::chrono::seconds(5)));
    CHECK_EQ(worker->snapshot().durable,1U);
    io->fail_write_at=3;
    CHECK_EQ(worker->admit(make_batch(2,2,1)).error,JournalAdmissionError::None);
    CHECK(!worker->wait_for_processed(2,std::chrono::steady_clock::now()+std::chrono::seconds(5)));
    const auto faulted=worker->snapshot();
    CHECK_EQ(faulted.state,JournalWorkerState::Faulted);
    CHECK(faulted.fault);
    CHECK_EQ(faulted.durable,1U);
    CHECK(faulted.last_durable);
    if(faulted.last_durable)CHECK_EQ(faulted.last_durable->batch.value,1U);
    CHECK_EQ(worker->acknowledge(ack(1,1)).status,JournalAckStatus::Accepted);
    CHECK_EQ(worker->acknowledge(ack(2,2)).status,JournalAckStatus::FutureBoundary);
    CHECK_EQ(worker->snapshot().durable,1U);
}
TEST_CASE(JOURNAL_WORKER_d2_ack_does_zero_io_after_stop){
    auto io=std::make_shared<FakeIo>();
    auto worker=make_worker("fake.journal",config(4,io));
    CHECK_EQ(worker->admit(make_batch(1,1,0)).error,JournalAdmissionError::None);
    CHECK(worker->wait_for_processed(1,std::chrono::steady_clock::now()+std::chrono::seconds(5)));
    const auto stopped=worker->stop();
    CHECK(stopped.ok);
    const auto writes=io->writes;
    const auto flushes=io->flushes;
    CHECK_EQ(worker->acknowledge(ack(1,1)).status,JournalAckStatus::Accepted);
    CHECK_EQ(worker->acknowledge(ack(1,1)).status,JournalAckStatus::Duplicate);
    CHECK_EQ(worker->acknowledge(ack(2,2)).status,JournalAckStatus::FutureBoundary);
    CHECK_EQ(io->writes,writes);
    CHECK_EQ(io->flushes,flushes);
}
TEST_CASE(JOURNAL_WORKER_d2_stop_ack_concurrent){
    auto io=std::make_shared<FakeIo>();
    auto worker=make_worker("fake.journal",config(4,io));
    CHECK_EQ(worker->admit(make_batch(1,1,0)).error,JournalAdmissionError::None);
    CHECK(worker->wait_for_processed(1,std::chrono::steady_clock::now()+std::chrono::seconds(5)));
    std::latch gate{2};
    JournalAckStatus status=JournalAckStatus::InvalidBoundary;
    std::uint64_t acknowledged{};
    std::thread acker([&]{
        gate.arrive_and_wait();
        const auto result=worker->acknowledge(ack(1,1));
        status=result.status;
        acknowledged=result.acknowledged_sequence;
    });
    gate.arrive_and_wait();
    const auto stopped=worker->stop();
    acker.join();
    CHECK_EQ(status,JournalAckStatus::Accepted);
    CHECK_EQ(acknowledged,1U);
    CHECK(stopped.ok);
    CHECK_EQ(worker->snapshot().durable,1U);
}
TEST_CASE(JOURNAL_WORKER_d2_snapshot_version_monotonic){
    auto io=std::make_shared<FakeIo>();
    auto worker=make_worker("fake.journal",config(4,io));
    WorkerStopGuard guard{worker.get()};
    std::uint64_t previous=worker->snapshot().snapshot_version;
    auto observe=[&]{
        const auto current=worker->snapshot().snapshot_version;
        CHECK(current>=previous);
        previous=current;
    };
    observe();
    CHECK_EQ(worker->admit(make_batch(1,1,0)).error,JournalAdmissionError::None);
    observe();
    CHECK(worker->wait_for_processed(1,std::chrono::steady_clock::now()+std::chrono::seconds(5)));
    observe();
    const auto accepted=worker->acknowledge(ack(1,1));
    CHECK_EQ(accepted.status,JournalAckStatus::Accepted);
    observe();
    CHECK(previous>0U);
}
TEST_CASE(JOURNAL_WORKER_d3_ack_matches_c2_on_same_boundaries){
    DiffSyncSink sink;
    JournalWriter c2(sink,{identity(),3,header()});
    CHECK_EQ(c2.append(make_batch(1,1,0)).error,JournalAppendError::None);
    CHECK_EQ(c2.append(make_batch(2,2,1)).error,JournalAppendError::None);
    CHECK_EQ(c2.sync_durable().error,JournalSyncError::None);
    auto io=std::make_shared<FakeIo>();
    auto worker=make_worker("fake.journal",config(4,io));
    WorkerStopGuard guard{worker.get()};
    CHECK_EQ(worker->admit(make_batch(1,1,0)).error,JournalAdmissionError::None);
    CHECK_EQ(worker->admit(make_batch(2,2,1)).error,JournalAdmissionError::None);
    CHECK(worker->wait_for_processed(2,std::chrono::steady_clock::now()+std::chrono::seconds(5)));
    CHECK_EQ(c2.snapshot().durable_sequence,2U);
    CHECK_EQ(worker->snapshot().durable,2U);
    const std::vector<JournalDurabilityAcknowledgement> cases={
        ack(0,0),ack(1,0),ack(2,1),ack(3,3),ack(2,3),ack(1,1),
        ack(2,2),ack(2,2),
        ack(2,2,{{"other.journal"},{1}}),
        ack(2,2,{{"c3c.test.journal"},{2}}),
        ack(1,1,{{"other.journal"},{1}}),
        ack(9,9,{{"c3c.test.journal"},{2}})};
    for(const auto& value:cases){
        const auto c2r=c2.acknowledge(value);
        const auto c3r=worker->acknowledge(value);
        CHECK_EQ(c2r.status,c3r.status);
        CHECK_EQ(c2r.acknowledged_sequence,c3r.acknowledged_sequence);
    }
    CHECK_EQ(c2.snapshot().acknowledged_sequence,worker->snapshot().acknowledged_sequence);
    CHECK_EQ(c2.snapshot().acknowledged_sequence,2U);
}
TEST_CASE(JOURNAL_WORKER_d3_ack_empty_durable_matches_c2){
    DiffSyncSink sink;
    JournalWriter c2(sink,{identity(),3,header()});
    auto io=std::make_shared<FakeIo>();
    auto worker=make_worker("fake.journal",config(2,io));
    WorkerStopGuard guard{worker.get()};
    const std::vector<JournalDurabilityAcknowledgement> cases={ack(0,0),ack(1,0),ack(1,1),ack(2,2)};
    for(const auto& value:cases){
        const auto c2r=c2.acknowledge(value);
        const auto c3r=worker->acknowledge(value);
        CHECK_EQ(c2r.status,c3r.status);
        CHECK_EQ(c2r.acknowledged_sequence,c3r.acknowledged_sequence);
    }
    CHECK_EQ(worker->acknowledge(ack(0,0)).status,JournalAckStatus::InvalidBoundary);
    CHECK_EQ(worker->acknowledge(ack(1,1)).status,JournalAckStatus::NotDurable);
    CHECK_EQ(worker->snapshot().acknowledged_sequence,0U);
    CHECK(!worker->snapshot().last_acknowledged);
}
TEST_CASE(JOURNAL_WORKER_d3_ack_after_fault_matches_c2_sync_failure){
    DiffSyncSink sink;
    JournalWriter c2(sink,{identity(),3,header()});
    CHECK_EQ(c2.append(make_batch(1,1,0)).error,JournalAppendError::None);
    CHECK_EQ(c2.sync_durable().error,JournalSyncError::None);
    CHECK_EQ(c2.append(make_batch(2,2,1)).error,JournalAppendError::None);
    sink.fail_sync=true;
    CHECK_EQ(c2.sync_durable().error,JournalSyncError::SyncFailed);
    CHECK_EQ(c2.snapshot().state,JournalWriterState::Poisoned);
    auto io=std::make_shared<FakeIo>();
    auto worker=make_worker("fake.journal",config(4,io));
    WorkerStopGuard guard{worker.get()};
    CHECK_EQ(worker->admit(make_batch(1,1,0)).error,JournalAdmissionError::None);
    CHECK(worker->wait_for_processed(1,std::chrono::steady_clock::now()+std::chrono::seconds(5)));
    io->fail_flush_at=3;
    CHECK_EQ(worker->admit(make_batch(2,2,1)).error,JournalAdmissionError::None);
    CHECK(!worker->wait_for_processed(2,std::chrono::steady_clock::now()+std::chrono::seconds(5)));
    CHECK_EQ(worker->snapshot().state,JournalWorkerState::Faulted);
    CHECK_EQ(worker->snapshot().durable,1U);
    const std::vector<JournalDurabilityAcknowledgement> cases={ack(1,1),ack(1,1),ack(2,2)};
    for(const auto& value:cases){
        const auto c2r=c2.acknowledge(value);
        const auto c3r=worker->acknowledge(value);
        CHECK_EQ(c2r.status,c3r.status);
        CHECK_EQ(c2r.acknowledged_sequence,c3r.acknowledged_sequence);
    }
    CHECK_EQ(worker->acknowledge(ack(2,2)).status,JournalAckStatus::FutureBoundary);
    CHECK_EQ(worker->snapshot().durable,1U);
}
TEST_CASE(JOURNAL_WORKER_d3_ack_vs_publish_race){
    auto io=std::make_shared<FakeIo>();
    auto gate=std::make_shared<Gate>();
    auto block=std::make_shared<std::atomic<bool>>(false);
    auto cfg=config(4,io);
    cfg.before_durable_publish_hook=[gate,block]{if(block->load())gate->block();};
    auto worker=make_worker("fake.journal",std::move(cfg));
    WorkerStopGuard guard{worker.get()};
    CHECK_EQ(worker->admit(make_batch(1,1,0)).error,JournalAdmissionError::None);
    CHECK(worker->wait_for_processed(1,std::chrono::steady_clock::now()+std::chrono::seconds(5)));
    block->store(true);
    CHECK_EQ(worker->admit(make_batch(2,2,1)).error,JournalAdmissionError::None);
    CHECK(gate->wait_enter(std::chrono::milliseconds(5000)));
    const auto during=worker->snapshot();
    CHECK_EQ(during.durable,1U);
    CHECK(during.last_durable);
    if(during.last_durable)CHECK_EQ(during.last_durable->batch.value,1U);
    CHECK_EQ(during.written,2U);
    CHECK_EQ(during.admission.in_flight_batches,1U);
    CHECK_EQ(worker->acknowledge(ack(2,2)).status,JournalAckStatus::FutureBoundary);
    const auto after_ack=worker->snapshot();
    CHECK_EQ(after_ack.acknowledged_sequence,0U);
    CHECK_EQ(after_ack.admission.in_flight_batches,1U);
    CHECK_EQ(after_ack.durable,1U);
    gate->release();
    CHECK(worker->wait_for_processed(2,std::chrono::steady_clock::now()+std::chrono::seconds(5)));
    const auto published=worker->snapshot();
    CHECK_EQ(published.durable,2U);
    CHECK(published.last_durable);
    if(published.last_durable)CHECK_EQ(published.last_durable->batch.value,2U);
    CHECK_EQ(worker->acknowledge(ack(2,2)).status,JournalAckStatus::Accepted);
}
TEST_CASE(JOURNAL_WORKER_d3_snapshot_invariants_under_publish_concurrency){
    auto io=std::make_shared<FakeIo>();
    auto worker=make_worker("fake.journal",config(64,io));
    WorkerStopGuard guard{worker.get()};
    std::atomic<bool> done{false};
    std::atomic<int> violations{0};
    std::thread reader([&]{
        while(!done.load()){
            const auto s=worker->snapshot();
            bool ok=true;
            if(s.last_durable)ok=ok && s.last_durable->last.value==s.durable;
            else ok=ok && s.durable==0U;
            if(s.last_written)ok=ok && s.last_written->last.value==s.written;
            else ok=ok && s.written==0U;
            ok=ok && s.acknowledged_sequence<=s.durable;
            ok=ok && s.durable<=s.written;
            ok=ok && s.written<=s.writer_produced;
            ok=ok && s.writer_produced<=s.admitted_sequence;
            ok=ok && s.admitted_sequence==s.admission.produced_sequence;
            if(!ok)++violations;
        }
    });
    for(std::uint64_t i=1;i<=50;++i)
        CHECK_EQ(worker->admit(make_batch(i,i,i-1)).error,JournalAdmissionError::None);
    CHECK(worker->wait_for_processed(50,std::chrono::steady_clock::now()+std::chrono::seconds(10)));
    done.store(true);
    reader.join();
    CHECK_EQ(violations.load(),0);
    CHECK_EQ(worker->snapshot().durable,50U);
}
TEST_CASE(JOURNAL_WORKER_d3_admission_no_hole_after_fault){
    auto io=std::make_shared<FakeIo>();
    io->fail_batch_write=true;
    auto worker=make_worker("fake.journal",config(2,io));
    WorkerStopGuard guard{worker.get()};
    CHECK_EQ(worker->admit(make_batch(1,1,0)).error,JournalAdmissionError::None);
    CHECK(!worker->wait_for_processed(1,std::chrono::steady_clock::now()+std::chrono::seconds(5)));
    const auto faulted=worker->snapshot();
    CHECK_EQ(faulted.state,JournalWorkerState::Faulted);
    CHECK_EQ(faulted.admission.produced_sequence,1U);
    CHECK_EQ(faulted.written,0U);
    CHECK_EQ(faulted.durable,0U);
    const auto rejected=worker->admit(make_batch(2,2,1));
    CHECK(rejected.error==JournalAdmissionError::Stopped || rejected.error==JournalAdmissionError::Poisoned);
    CHECK(!rejected.accepted);
    CHECK(!rejected.boundary_consumed);
    CHECK_EQ(worker->snapshot().admission.produced_sequence,1U);
}
TEST_CASE(JOURNAL_WORKER_d3_ack_vs_fault_no_deadlock){
    auto io=std::make_shared<FakeIo>();
    auto worker=make_worker("fake.journal",config(4,io));
    CHECK_EQ(worker->admit(make_batch(1,1,0)).error,JournalAdmissionError::None);
    CHECK(worker->wait_for_processed(1,std::chrono::steady_clock::now()+std::chrono::seconds(5)));
    std::latch gate{2};
    JournalAckStatus status=JournalAckStatus::InvalidBoundary;
    std::thread acker([&]{
        gate.arrive_and_wait();
        status=worker->acknowledge(ack(1,1)).status;
    });
    io->fail_write_at=3;
    gate.arrive_and_wait();
    CHECK_EQ(worker->admit(make_batch(2,2,1)).error,JournalAdmissionError::None);
    CHECK(!worker->wait_for_processed(2,std::chrono::steady_clock::now()+std::chrono::seconds(5)));
    acker.join();
    CHECK_EQ(status,JournalAckStatus::Accepted);
    const auto faulted=worker->snapshot();
    CHECK_EQ(faulted.state,JournalWorkerState::Faulted);
    CHECK_EQ(faulted.durable,1U);
    CHECK_EQ(worker->acknowledge(ack(2,2)).status,JournalAckStatus::FutureBoundary);
    const auto stopped=worker->stop();
    CHECK(!stopped.ok);
    CHECK_EQ(io->close_calls,1U);
}
TEST_CASE(JOURNAL_WORKER_d3_stop_preserves_durable_single_close){
    auto io=std::make_shared<FakeIo>();
    auto worker=make_worker("fake.journal",config(4,io));
    CHECK_EQ(worker->admit(make_batch(1,1,0)).error,JournalAdmissionError::None);
    CHECK(worker->wait_for_processed(1,std::chrono::steady_clock::now()+std::chrono::seconds(5)));
    const auto before=worker->snapshot();
    const auto first=worker->stop();
    CHECK(first.ok);
    CHECK_EQ(io->close_calls,1U);
    const auto after=worker->snapshot();
    CHECK_EQ(after.durable,before.durable);
    CHECK(after.last_durable);
    CHECK(before.last_durable);
    if(after.last_durable && before.last_durable)
        CHECK(after.last_durable->last==before.last_durable->last);
    CHECK_EQ(worker->acknowledge(ack(1,1)).status,JournalAckStatus::Accepted);
    const auto second=worker->stop();
    CHECK(second.ok);
    CHECK_EQ(io->close_calls,1U);
}
TEST_CASE(JOURNAL_WORKER_d3_ack_zero_io_real_win32){
    TempDir temp;
    const auto path=temp.path/"ack-zero-io.journal";
    auto io=std::make_shared<Win32CountingIo>();
    auto worker=make_worker(path,config(4,io));
    CHECK_EQ(worker->admit(make_batch(1,1,0)).error,JournalAdmissionError::None);
    CHECK(worker->wait_for_processed(1,std::chrono::steady_clock::now()+std::chrono::seconds(5)));
    const auto stopped=worker->stop();
    CHECK(stopped.ok);
    CHECK_EQ(io->closes,1U);
    const auto bytes_before=read_all(path);
    const auto writes=io->writes;
    const auto flushes=io->flushes;
    const auto admission_before=worker->snapshot().admission;
    CHECK_EQ(worker->acknowledge(ack(1,1)).status,JournalAckStatus::Accepted);
    CHECK_EQ(worker->acknowledge(ack(1,1)).status,JournalAckStatus::Duplicate);
    CHECK_EQ(worker->acknowledge(ack(2,2)).status,JournalAckStatus::FutureBoundary);
    CHECK_EQ(io->writes,writes);
    CHECK_EQ(io->flushes,flushes);
    CHECK_EQ(io->closes,1U);
    const auto bytes_after=read_all(path);
    CHECK(bytes_before==bytes_after);
    const auto expected=encode_journal_batch(make_batch(1,1,0),header());
    CHECK_EQ(bytes_after.size(),journal_file_header_size+expected.bytes.size());
    CHECK(std::equal(expected.bytes.begin(),expected.bytes.end(),
        bytes_after.begin()+static_cast<std::ptrdiff_t>(journal_file_header_size)));
    const auto admission_after=worker->snapshot().admission;
    CHECK_EQ(admission_before.produced_sequence,admission_after.produced_sequence);
    CHECK_EQ(admission_before.in_flight_batches,admission_after.in_flight_batches);
    CHECK_EQ(admission_before.queued_memory_bytes,admission_after.queued_memory_bytes);
    CHECK_EQ(admission_before.in_flight_memory_bytes,admission_after.in_flight_memory_bytes);
}
TEST_CASE(JOURNAL_WORKER_d3_snapshot_version_reject_and_duplicate){
    auto io=std::make_shared<FakeIo>();
    auto worker=make_worker("fake.journal",config(4,io));
    WorkerStopGuard guard{worker.get()};
    CHECK_EQ(worker->admit(make_batch(1,1,0)).error,JournalAdmissionError::None);
    CHECK(worker->wait_for_processed(1,std::chrono::steady_clock::now()+std::chrono::seconds(5)));
    const auto base=worker->snapshot().snapshot_version;
    CHECK_EQ(worker->acknowledge(ack(2,2)).status,JournalAckStatus::FutureBoundary);
    CHECK_EQ(worker->acknowledge(ack(1,0)).status,JournalAckStatus::InvalidBoundary);
    CHECK_EQ(worker->acknowledge(ack(1,1,{{"other.journal"},{1}})).status,JournalAckStatus::WrongIdentity);
    CHECK_EQ(worker->snapshot().snapshot_version,base);
    const auto accepted=worker->acknowledge(ack(1,1));
    CHECK_EQ(accepted.status,JournalAckStatus::Accepted);
    CHECK_EQ(accepted.snapshot_version,base+1);
    CHECK_EQ(worker->snapshot().snapshot_version,base+1);
    CHECK_EQ(worker->acknowledge(ack(1,1)).status,JournalAckStatus::Duplicate);
    CHECK_EQ(worker->snapshot().snapshot_version,base+1);
}
TEST_CASE(JOURNAL_WORKER_p1_prepare_failure_last_written_append){
    run_prepare_failure_case(1);
}
TEST_CASE(JOURNAL_WORKER_p1_prepare_failure_last_durable_append){
    run_prepare_failure_case(2);
}
TEST_CASE(JOURNAL_WORKER_p1_prepare_failure_last_written_sync){
    run_prepare_failure_case(3);
}
TEST_CASE(JOURNAL_WORKER_p1_prepare_failure_last_durable_sync){
    run_prepare_failure_case(4);
}
TEST_CASE(JOURNAL_WORKER_p1_ack_old_durable_survives_prepare_failure){
    auto io=std::make_shared<FakeIo>();
    auto failure=std::make_shared<PrepareFailure>();
    auto cfg=config(4,io);
    cfg.publish_prepare_hook=[failure](unsigned i){(*failure)(i);};
    auto worker=make_worker("fake.journal",std::move(cfg));
    WorkerStopGuard guard{worker.get()};
    CHECK_EQ(worker->admit(make_batch(1,1,0)).error,JournalAdmissionError::None);
    CHECK(worker->wait_for_processed(1,std::chrono::steady_clock::now()+std::chrono::seconds(5)));
    CHECK_EQ(worker->snapshot().durable,std::uint64_t{1});
    failure->throw_on.store(7);
    CHECK_EQ(worker->admit(make_batch(2,2,1)).error,JournalAdmissionError::None);
    CHECK(!worker->wait_for_processed(2,std::chrono::steady_clock::now()+std::chrono::seconds(5)));
    const auto snapshot=worker->snapshot();
    CHECK_EQ(snapshot.state,JournalWorkerState::Faulted);
    CHECK_EQ(snapshot.durable,std::uint64_t{1});
    CHECK_EQ(snapshot.written,std::uint64_t{2});
    CHECK(snapshot.last_durable);
    if(snapshot.last_durable)CHECK_EQ(snapshot.last_durable->batch.value,std::uint64_t{1});
    CHECK(snapshot.last_written);
    if(snapshot.last_written)CHECK_EQ(snapshot.last_written->batch.value,std::uint64_t{2});
    check_snapshot_consistent(snapshot);
    CHECK_EQ(worker->acknowledge(ack(1,1)).status,JournalAckStatus::Accepted);
    CHECK_EQ(worker->acknowledge(ack(1,1)).status,JournalAckStatus::Duplicate);
    CHECK_EQ(worker->acknowledge(ack(2,2)).status,JournalAckStatus::FutureBoundary);
    CHECK_EQ(worker->snapshot().durable,std::uint64_t{1});
    const auto stopped=worker->stop();
    CHECK(!stopped.ok);
}
TEST_CASE(JOURNAL_WORKER_p1_prepare_hook_noop_preserves_normal_path){
    auto io=std::make_shared<FakeIo>();
    auto failure=std::make_shared<PrepareFailure>();
    auto cfg=config(4,io);
    cfg.publish_prepare_hook=[failure](unsigned i){(*failure)(i);};
    auto worker=make_worker("fake.journal",std::move(cfg));
    WorkerStopGuard guard{worker.get()};
    CHECK_EQ(worker->admit(make_batch(1,1,0)).error,JournalAdmissionError::None);
    CHECK(worker->wait_for_processed(1,std::chrono::steady_clock::now()+std::chrono::seconds(5)));
    const auto snapshot=worker->snapshot();
    CHECK_EQ(snapshot.written,std::uint64_t{1});
    CHECK_EQ(snapshot.durable,std::uint64_t{1});
    CHECK(snapshot.last_written);
    CHECK(snapshot.last_durable);
    check_snapshot_consistent(snapshot);
    CHECK_EQ(worker->acknowledge(ack(1,1)).status,JournalAckStatus::Accepted);
    CHECK(failure->calls.load()>=4);
}

// ---- C3-E2: in-process fault matrix ----
TEST_CASE(JOURNAL_WORKER_e2_admit_take_complete_budget_interleaving){
    auto io=std::make_shared<FakeIo>();
    auto gate=std::make_shared<Gate>();
    auto cfg=config(3,io);
    cfg.after_take_hook=[gate]{gate->block();};
    auto worker=make_worker("fake.journal",std::move(cfg));
    WorkerStopGuard guard{worker.get()};
    GateReleaser releaser{gate};
    const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(5);
    CHECK_EQ(worker->admit(make_batch(1,1,0)).error,JournalAdmissionError::None);
    CHECK(gate->wait_enter(std::chrono::milliseconds(5000)));
    const auto in_flight=worker->snapshot();
    CHECK_EQ(in_flight.admission.in_flight_batches,std::size_t{1});
    CHECK_EQ(in_flight.admission.queued_batches,std::size_t{0});
    CHECK(in_flight.admission.in_flight_wire_bytes>0U);
    CHECK(in_flight.admission.in_flight_memory_bytes>0U);
    CHECK(in_flight.admission.in_flight_wire_bytes<=in_flight.admission.max_queued_wire_bytes);
    CHECK(in_flight.admission.in_flight_memory_bytes<=in_flight.admission.max_queued_memory_bytes);
    CHECK_EQ(worker->admit(make_batch(2,2,1)).error,JournalAdmissionError::None);
    const auto both=worker->snapshot();
    CHECK_EQ(both.admission.in_flight_batches,std::size_t{1});
    CHECK_EQ(both.admission.queued_batches,std::size_t{1});
    CHECK(both.admission.queued_wire_bytes>0U);
    CHECK(both.admission.queued_memory_bytes>0U);
    CHECK(both.admission.queued_wire_bytes+both.admission.in_flight_wire_bytes<=
        both.admission.max_queued_wire_bytes);
    CHECK(both.admission.queued_memory_bytes+both.admission.in_flight_memory_bytes<=
        both.admission.max_queued_memory_bytes);
    CHECK_EQ(both.admitted_sequence,std::uint64_t{2});
    gate->release();
    CHECK(worker->wait_for_processed(2,deadline));
    const auto done=worker->snapshot();
    CHECK_EQ(done.admission.queued_batches,std::size_t{0});
    CHECK_EQ(done.admission.in_flight_batches,std::size_t{0});
    CHECK_EQ(done.admission.queued_wire_bytes,std::size_t{0});
    CHECK_EQ(done.admission.queued_memory_bytes,std::size_t{0});
    CHECK_EQ(done.admission.in_flight_wire_bytes,std::size_t{0});
    CHECK_EQ(done.admission.in_flight_memory_bytes,std::size_t{0});
    CHECK_EQ(done.written,std::uint64_t{2});
    CHECK_EQ(done.durable,std::uint64_t{2});
}
TEST_CASE(JOURNAL_WORKER_e2_fault_with_queued_residue_stop_bounded){
    auto io=std::make_shared<FakeIo>();
    auto gate=std::make_shared<Gate>();
    auto cfg=config(4,io);
    cfg.before_take_hook=[gate]{gate->block();};
    auto worker=make_worker("fake.journal",std::move(cfg));
    WorkerStopGuard stop_guard{worker.get()};
    GateReleaser releaser{gate};
    const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(5);
    CHECK_EQ(worker->admit(make_batch(1,1,0)).error,JournalAdmissionError::None);
    CHECK_EQ(worker->admit(make_batch(2,2,1)).error,JournalAdmissionError::None);
    CHECK_EQ(worker->admit(make_batch(3,3,2)).error,JournalAdmissionError::None);
    CHECK_EQ(worker->snapshot().admission.queued_batches,std::size_t{3});
    io->fail_write_at=3;
    gate->release();
    CHECK(!worker->wait_for_processed(3,deadline));
    CHECK(wait_for_snapshot(*worker,[](const JournalWorkerSnapshot& s){
        return s.state==JournalWorkerState::Faulted;
    },std::chrono::seconds(5)));
    const auto faulted=worker->snapshot();
    CHECK_EQ(faulted.state,JournalWorkerState::Faulted);
    CHECK(faulted.fault);
    CHECK(faulted.admission.closed);
    CHECK(!faulted.admission.accepting);
    CHECK_EQ(faulted.admitted_sequence,std::uint64_t{3});
    CHECK_EQ(faulted.admission.produced_sequence,std::uint64_t{3});
    CHECK_EQ(faulted.written,std::uint64_t{1});
    CHECK_EQ(faulted.durable,std::uint64_t{1});
    CHECK(faulted.last_written);
    if(faulted.last_written)CHECK_EQ(faulted.last_written->batch.value,std::uint64_t{1});
    CHECK(faulted.last_durable);
    if(faulted.last_durable)CHECK_EQ(faulted.last_durable->batch.value,std::uint64_t{1});
    CHECK_EQ(faulted.admission.queued_batches,std::size_t{1});
    // Faulted publication is not a settlement barrier: in-flight may be 1 here.
    CHECK(faulted.admission.in_flight_batches<=std::size_t{1});
    CHECK(faulted.admission.queued_wire_bytes>0U);
    CHECK(faulted.admission.queued_wire_bytes+faulted.admission.in_flight_wire_bytes<=
        faulted.admission.max_queued_wire_bytes);
    CHECK(faulted.admission.queued_memory_bytes+faulted.admission.in_flight_memory_bytes<=
        faulted.admission.max_queued_memory_bytes);
    CHECK_EQ(worker->acknowledge(ack(1,1)).status,JournalAckStatus::Accepted);
    CHECK_EQ(worker->acknowledge(ack(2,2)).status,JournalAckStatus::FutureBoundary);
    const auto rejected=worker->admit(make_batch(4,4,3));
    CHECK(!rejected.accepted);
    CHECK(!rejected.boundary_consumed);
    CHECK_EQ(worker->snapshot().admission.produced_sequence,std::uint64_t{3});
    CHECK(wait_for_snapshot(*worker,[](const JournalWorkerSnapshot& s){
        return s.admission.in_flight_batches==0;
    },std::chrono::seconds(5)));
    const auto settled=worker->snapshot();
    CHECK_EQ(settled.admission.in_flight_batches,std::size_t{0});
    CHECK_EQ(settled.admission.in_flight_wire_bytes,std::size_t{0});
    CHECK_EQ(settled.admission.in_flight_memory_bytes,std::size_t{0});
    CHECK_EQ(settled.admission.queued_batches,std::size_t{1});
    CHECK(settled.admission.queued_wire_bytes>0U);
    CHECK(settled.admission.queued_memory_bytes>0U);
    CHECK(settled.admission.queued_wire_bytes<=settled.admission.max_queued_wire_bytes);
    CHECK(settled.admission.queued_memory_bytes<=settled.admission.max_queued_memory_bytes);
    const auto stopped=worker->stop();
    CHECK(!stopped.ok);
    CHECK(stopped.joined);
    CHECK(stopped.closed);
    CHECK(!stopped.timed_out);
    CHECK(!stopped.exception);
    CHECK_EQ(io->close_calls,std::size_t{1});
    const auto after_stop=worker->snapshot();
    CHECK_EQ(after_stop.admission.queued_batches,std::size_t{1});
    CHECK_EQ(after_stop.admission.in_flight_batches,std::size_t{0});
    CHECK_EQ(after_stop.admission.in_flight_wire_bytes,std::size_t{0});
    CHECK(after_stop.admission.queued_wire_bytes<=after_stop.admission.max_queued_wire_bytes);
    const auto again=worker->stop();
    CHECK(!again.ok);
    CHECK_EQ(io->close_calls,std::size_t{1});
}
TEST_CASE(JOURNAL_WORKER_e2_fault_publication_token_release_window){
    auto io=std::make_shared<FakeIo>();
    auto take_gate=std::make_shared<Gate>();
    auto fault_gate=std::make_shared<Gate>();
    auto after_take_calls=std::make_shared<std::atomic<int>>(0);
    auto cfg=config(4,io);
    cfg.before_take_hook=[take_gate]{take_gate->block();};
    cfg.after_take_hook=[after_take_calls]{
        if(++*after_take_calls==2)throw std::runtime_error("injected fault-window exception");
    };
    cfg.fault_hook=[fault_gate](JournalWorker&){fault_gate->block();};
    auto worker=make_worker("fake.journal",std::move(cfg));
    WorkerStopGuard stop_guard{worker.get()};
    GateReleaser take_releaser{take_gate};
    GateReleaser fault_releaser{fault_gate};
    CHECK_EQ(worker->admit(make_batch(1,1,0)).error,JournalAdmissionError::None);
    CHECK_EQ(worker->admit(make_batch(2,2,1)).error,JournalAdmissionError::None);
    CHECK_EQ(worker->admit(make_batch(3,3,2)).error,JournalAdmissionError::None);
    CHECK_EQ(worker->snapshot().admission.queued_batches,std::size_t{3});
    take_gate->release();
    CHECK(fault_gate->wait_enter(std::chrono::seconds(5)));
    // Frozen between Faulted publication and complete_item().
    const auto frozen=worker->snapshot();
    CHECK_EQ(frozen.state,JournalWorkerState::Faulted);
    CHECK(frozen.fault);
    CHECK(frozen.admission.closed);
    CHECK(!frozen.admission.accepting);
    CHECK_EQ(frozen.admitted_sequence,std::uint64_t{3});
    CHECK_EQ(frozen.admission.produced_sequence,std::uint64_t{3});
    CHECK_EQ(frozen.written,std::uint64_t{1});
    CHECK_EQ(frozen.durable,std::uint64_t{1});
    CHECK(frozen.last_written);
    if(frozen.last_written)CHECK_EQ(frozen.last_written->batch.value,std::uint64_t{1});
    CHECK(frozen.last_durable);
    if(frozen.last_durable)CHECK_EQ(frozen.last_durable->batch.value,std::uint64_t{1});
    CHECK_EQ(frozen.admission.queued_batches,std::size_t{1});
    CHECK_EQ(frozen.admission.in_flight_batches,std::size_t{1});
    CHECK(frozen.admission.queued_wire_bytes>0U);
    CHECK(frozen.admission.in_flight_wire_bytes>0U);
    CHECK(frozen.admission.queued_wire_bytes+frozen.admission.in_flight_wire_bytes<=
        frozen.admission.max_queued_wire_bytes);
    CHECK(frozen.admission.queued_memory_bytes+frozen.admission.in_flight_memory_bytes<=
        frozen.admission.max_queued_memory_bytes);
    const auto rejected=worker->admit(make_batch(4,4,3));
    CHECK(!rejected.accepted);
    CHECK(!rejected.boundary_consumed);
    CHECK_EQ(rejected.error,JournalAdmissionError::Stopped);
    CHECK_EQ(worker->snapshot().admission.produced_sequence,std::uint64_t{3});
    const auto writes_before_ack=io->writes;
    CHECK_EQ(worker->acknowledge(ack(1,1)).status,JournalAckStatus::Accepted);
    CHECK_EQ(worker->acknowledge(ack(2,2)).status,JournalAckStatus::FutureBoundary);
    CHECK_EQ(io->writes,writes_before_ack);
    fault_gate->release();
    CHECK(wait_for_snapshot(*worker,[](const JournalWorkerSnapshot& s){
        return s.admission.in_flight_batches==0;
    },std::chrono::seconds(5)));
    const auto settled=worker->snapshot();
    CHECK_EQ(settled.state,JournalWorkerState::Faulted);
    CHECK_EQ(settled.admission.in_flight_batches,std::size_t{0});
    CHECK_EQ(settled.admission.in_flight_wire_bytes,std::size_t{0});
    CHECK_EQ(settled.admission.in_flight_memory_bytes,std::size_t{0});
    CHECK_EQ(settled.admission.queued_batches,std::size_t{1});
    CHECK(settled.admission.queued_wire_bytes>0U);
    CHECK(settled.admission.queued_memory_bytes>0U);
    CHECK(settled.admission.queued_wire_bytes<=settled.admission.max_queued_wire_bytes);
    CHECK(settled.admission.queued_memory_bytes<=settled.admission.max_queued_memory_bytes);
    const auto stopped=worker->stop();
    CHECK(!stopped.ok);
    CHECK(stopped.joined);
    CHECK(stopped.closed);
    CHECK(!stopped.timed_out);
    CHECK(stopped.exception);
    CHECK_EQ(io->close_calls,std::size_t{1});
    const auto after_stop=worker->snapshot();
    CHECK_EQ(after_stop.admission.queued_batches,std::size_t{1});
    CHECK_EQ(after_stop.admission.in_flight_batches,std::size_t{0});
    const auto again=worker->stop();
    CHECK(!again.ok);
    CHECK(again.exception);
    CHECK_EQ(io->close_calls,std::size_t{1});
}
TEST_CASE(JOURNAL_WORKER_e2_short_write_completes){
    auto io=std::make_shared<FakeIo>();
    io->max_write_chunk=3;
    auto worker=make_worker("fake.journal",config(2,io));
    WorkerStopGuard guard{worker.get()};
    const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(5);
    CHECK_EQ(worker->admit(make_batch()).error,JournalAdmissionError::None);
    CHECK(worker->wait_for_processed(1,deadline));
    const auto s=worker->snapshot();
    CHECK_EQ(s.written,std::uint64_t{1});
    CHECK_EQ(s.durable,std::uint64_t{1});
    CHECK(s.last_written);
    CHECK(s.last_durable);
    if(s.last_written)CHECK_EQ(s.last_written->last.value,std::uint64_t{1});
    if(s.last_durable)CHECK_EQ(s.last_durable->last.value,std::uint64_t{1});
    CHECK(io->writes>3U);
    const auto expected=encode_journal_batch(make_batch(),header());
    CHECK_EQ(io->bytes.size(),static_cast<std::size_t>(journal_file_header_size)+expected.bytes.size());
    CHECK_EQ(worker->acknowledge(ack(1,1)).status,JournalAckStatus::Accepted);
}
TEST_CASE(JOURNAL_WORKER_e2_zero_progress_write_fault){
    auto io=std::make_shared<FakeIo>();
    io->zero_progress_write=true;
    auto worker=make_worker("fake.journal",config(2,io));
    WorkerStopGuard guard{worker.get()};
    CHECK_EQ(worker->admit(make_batch()).error,JournalAdmissionError::None);
    CHECK(!worker->wait_for_processed(1,std::chrono::steady_clock::now()+std::chrono::seconds(5)));
    const auto s=worker->snapshot();
    CHECK_EQ(s.state,JournalWorkerState::Faulted);
    CHECK(s.fault);
    if(s.fault)CHECK_EQ(s.fault->error,JournalAppendError::WriteFailed);
    CHECK_EQ(s.written,std::uint64_t{0});
    CHECK_EQ(s.durable,std::uint64_t{0});
    CHECK(!s.last_written);
    CHECK(!s.last_durable);
    CHECK_EQ(worker->acknowledge(ack(1,1)).status,JournalAckStatus::NotDurable);
}
TEST_CASE(JOURNAL_WORKER_e2_partial_write_then_fail_fault){
    auto io=std::make_shared<FakeIo>();
    io->partial_write_at=2;
    io->partial_write_bytes=3;
    auto worker=make_worker("fake.journal",config(2,io));
    WorkerStopGuard guard{worker.get()};
    CHECK_EQ(worker->admit(make_batch()).error,JournalAdmissionError::None);
    CHECK(!worker->wait_for_processed(1,std::chrono::steady_clock::now()+std::chrono::seconds(5)));
    const auto s=worker->snapshot();
    CHECK_EQ(s.state,JournalWorkerState::Faulted);
    CHECK(s.fault);
    if(s.fault){
        CHECK_EQ(s.fault->error,JournalAppendError::WriteFailed);
        CHECK(s.fault->io);
        CHECK_EQ(s.fault->io_error,std::int32_t{9});
    }
    CHECK_EQ(s.written,std::uint64_t{0});
    CHECK_EQ(s.durable,std::uint64_t{0});
    CHECK_EQ(io->bytes.size(),static_cast<std::size_t>(journal_file_header_size)+3U);
    CHECK_EQ(worker->acknowledge(ack(1,1)).status,JournalAckStatus::NotDurable);
}
TEST_CASE(JOURNAL_WORKER_e2_io_write_runtime_exception_maps_to_fault){
    auto io=std::make_shared<FakeIo>();
    io->throw_write_runtime=true;
    auto worker=make_worker("fake.journal",config(2,io));
    WorkerStopGuard guard{worker.get()};
    CHECK_EQ(worker->admit(make_batch()).error,JournalAdmissionError::None);
    CHECK(!worker->wait_for_processed(1,std::chrono::steady_clock::now()+std::chrono::seconds(5)));
    const auto s=worker->snapshot();
    CHECK_EQ(s.state,JournalWorkerState::Faulted);
    CHECK(s.fault);
    if(s.fault)CHECK_EQ(s.fault->error,JournalAppendError::WriteFailed);
    CHECK_EQ(s.written,std::uint64_t{0});
    CHECK_EQ(s.durable,std::uint64_t{0});
    const auto stopped=worker->stop();
    CHECK(!stopped.ok);
    CHECK(!stopped.exception);
}
TEST_CASE(JOURNAL_WORKER_e2_hook_bad_alloc_exception_preserved){
    auto io=std::make_shared<FakeIo>();
    auto cfg=config(2,io);
    cfg.after_take_hook=[](){throw std::bad_alloc();};
    auto worker=make_worker("fake.journal",std::move(cfg));
    CHECK_EQ(worker->admit(make_batch()).error,JournalAdmissionError::None);
    const auto stopped=worker->stop();
    CHECK(!stopped.ok);
    CHECK(stopped.exception);
    bool bad_alloc=false;
    if(stopped.exception){
        try{std::rethrow_exception(stopped.exception);}catch(const std::bad_alloc&){bad_alloc=true;}catch(...){}
    }
    CHECK(bad_alloc);
    CHECK_EQ(stopped.snapshot.written,std::uint64_t{0});
    CHECK_EQ(stopped.snapshot.durable,std::uint64_t{0});
}
TEST_CASE(JOURNAL_WORKER_e2_stop_for_timeout_while_blocked_in_write){
    auto io=std::make_shared<FakeIo>();
    io->block_write_at=2;
    auto worker=make_worker("fake.journal",config(2,io));
    WorkerStopGuard guard{worker.get()};
    WriteReleaser releaser{io};
    CHECK_EQ(worker->admit(make_batch()).error,JournalAdmissionError::None);
    CHECK(io->wait_for_write(std::chrono::milliseconds(5000)));
    const auto timed=worker->stop_for(std::chrono::steady_clock::now()+std::chrono::milliseconds(50));
    CHECK(timed.timed_out);
    CHECK(!timed.joined);
    CHECK(!timed.closed);
    CHECK(!timed.ok);
    CHECK_EQ(io->close_calls,std::size_t{0});
    CHECK_EQ(worker->snapshot().durable,std::uint64_t{0});
    io->release_write();
    const auto done=worker->stop();
    CHECK(done.ok);
    CHECK(done.joined);
    CHECK(done.closed);
    CHECK_EQ(done.snapshot.durable,std::uint64_t{1});
    CHECK_EQ(io->close_calls,std::size_t{1});
    CHECK_EQ(worker->acknowledge(ack(1,1)).status,JournalAckStatus::Accepted);
}
TEST_CASE(JOURNAL_WORKER_e2_flush_exception_is_fail_closed){
    for(int kind=0;kind<2;++kind){
        auto io=std::make_shared<FakeIo>();
        if(kind==0)io->throw_flush_bad_alloc=true;
        else io->throw_flush_runtime=true;
        auto worker=make_worker("fake.journal",config(2,io));
        CHECK_EQ(worker->admit(make_batch()).error,JournalAdmissionError::None);
        CHECK(!worker->wait_for_processed(1,std::chrono::steady_clock::now()+std::chrono::seconds(5)));
        const auto s=worker->snapshot();
        CHECK_EQ(s.state,JournalWorkerState::Faulted);
        CHECK(s.fault);
        if(s.fault)CHECK_EQ(s.fault->error,JournalAppendError::SyncFailed);
        CHECK_EQ(s.written,std::uint64_t{1});
        CHECK_EQ(s.durable,std::uint64_t{0});
        CHECK(!s.last_durable);
        CHECK_EQ(worker->acknowledge(ack(1,1)).status,JournalAckStatus::NotDurable);
        const auto stopped=worker->stop();
        CHECK(!stopped.ok);
        CHECK(!stopped.exception);
        CHECK_EQ(io->close_calls,std::size_t{1});
    }
}
TEST_CASE(JOURNAL_WORKER_e2_sync_failure_snapshot_and_ack){
    auto io=std::make_shared<FakeIo>();
    io->block_flush_at=3;
    io->fail_flush_after_block=true;
    auto worker=make_worker("fake.journal",config(4,io));
    WorkerStopGuard guard{worker.get()};
    FlushReleaser releaser{io};
    const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(5);
    CHECK_EQ(worker->admit(make_batch(1,1,0)).error,JournalAdmissionError::None);
    CHECK(worker->wait_for_processed(1,deadline));
    CHECK_EQ(worker->snapshot().durable,std::uint64_t{1});
    CHECK_EQ(worker->admit(make_batch(2,2,1)).error,JournalAdmissionError::None);
    CHECK(io->wait_for_flush(std::chrono::milliseconds(5000)));
    const auto during=worker->snapshot();
    CHECK_EQ(during.written,std::uint64_t{2});
    CHECK_EQ(during.durable,std::uint64_t{1});
    CHECK(during.last_written);
    CHECK(during.last_durable);
    if(during.last_written)CHECK_EQ(during.last_written->batch.value,std::uint64_t{2});
    if(during.last_durable)CHECK_EQ(during.last_durable->batch.value,std::uint64_t{1});
    CHECK_EQ(worker->acknowledge(ack(1,1)).status,JournalAckStatus::Accepted);
    CHECK_EQ(worker->acknowledge(ack(2,2)).status,JournalAckStatus::FutureBoundary);
    io->release();
    CHECK(!worker->wait_for_processed(2,deadline));
    const auto faulted=worker->snapshot();
    CHECK_EQ(faulted.state,JournalWorkerState::Faulted);
    CHECK_EQ(faulted.written,std::uint64_t{2});
    CHECK_EQ(faulted.durable,std::uint64_t{1});
    CHECK(faulted.last_durable);
    if(faulted.last_durable)CHECK_EQ(faulted.last_durable->batch.value,std::uint64_t{1});
    CHECK_EQ(worker->acknowledge(ack(1,1)).status,JournalAckStatus::Duplicate);
    CHECK_EQ(worker->acknowledge(ack(2,2)).status,JournalAckStatus::FutureBoundary);
    const auto stopped=worker->stop();
    CHECK(!stopped.ok);
    CHECK_EQ(io->close_calls,std::size_t{1});
}
TEST_CASE(JOURNAL_WORKER_e2_faulted_double_stop_stable){
    auto io=std::make_shared<FakeIo>();
    io->fail_batch_flush=true;
    auto worker=make_worker("fake.journal",config(2,io));
    CHECK_EQ(worker->admit(make_batch()).error,JournalAdmissionError::None);
    const auto first=worker->stop();
    CHECK(!first.ok);
    CHECK(first.joined);
    CHECK(first.closed);
    CHECK_EQ(first.snapshot.state,JournalWorkerState::Faulted);
    CHECK(first.snapshot.fault);
    CHECK_EQ(first.snapshot.durable,std::uint64_t{0});
    const auto second=worker->stop();
    CHECK(!second.ok);
    CHECK(second.joined);
    CHECK(second.closed);
    CHECK_EQ(second.snapshot.state,JournalWorkerState::Faulted);
    CHECK_EQ(io->close_calls,std::size_t{1});
    CHECK_EQ(worker->acknowledge(ack(1,1)).status,JournalAckStatus::NotDurable);
}
TEST_CASE(JOURNAL_WORKER_e2_win32_write_failure_real_file){
    TempDir temp;
    const auto path=temp.path/"e2-win32-write.journal";
    auto io=std::make_shared<Win32FaultIo>();
    io->fail_write_at=2;
    auto worker=make_worker(path,config(2,io));
    CHECK_EQ(worker->admit(make_batch()).error,JournalAdmissionError::None);
    CHECK(!worker->wait_for_processed(1,std::chrono::steady_clock::now()+std::chrono::seconds(5)));
    const auto s=worker->snapshot();
    CHECK_EQ(s.state,JournalWorkerState::Faulted);
    CHECK(s.fault);
    if(s.fault){
        CHECK_EQ(s.fault->error,JournalAppendError::WriteFailed);
        CHECK(s.fault->io);
        CHECK_EQ(s.fault->io_error,static_cast<std::int32_t>(Win32FaultIo::injected_write_error));
    }
    CHECK_EQ(s.written,std::uint64_t{0});
    CHECK_EQ(s.durable,std::uint64_t{0});
    CHECK_EQ(io->writes,std::size_t{2});
    const auto stopped=worker->stop();
    CHECK(!stopped.ok);
    CHECK_EQ(io->closes,std::size_t{1});
    const auto bytes=read_all(path);
    CHECK_EQ(bytes.size(),static_cast<std::size_t>(journal_file_header_size));
    CHECK_EQ(worker->acknowledge(ack(1,1)).status,JournalAckStatus::NotDurable);
}
TEST_CASE(JOURNAL_WORKER_e2_win32_flush_failure_real_file){
    TempDir temp;
    const auto path=temp.path/"e2-win32-flush.journal";
    auto io=std::make_shared<Win32FaultIo>();
    io->fail_flush_at=2;
    auto worker=make_worker(path,config(2,io));
    CHECK_EQ(worker->admit(make_batch()).error,JournalAdmissionError::None);
    CHECK(!worker->wait_for_processed(1,std::chrono::steady_clock::now()+std::chrono::seconds(5)));
    const auto s=worker->snapshot();
    CHECK_EQ(s.state,JournalWorkerState::Faulted);
    CHECK(s.fault);
    if(s.fault){
        CHECK_EQ(s.fault->error,JournalAppendError::SyncFailed);
        CHECK(s.fault->io);
        CHECK_EQ(s.fault->io_error,static_cast<std::int32_t>(Win32FaultIo::injected_flush_error));
    }
    CHECK_EQ(s.written,std::uint64_t{1});
    CHECK_EQ(s.durable,std::uint64_t{0});
    CHECK(s.last_written);
    CHECK(!s.last_durable);
    const auto stopped=worker->stop();
    CHECK(!stopped.ok);
    CHECK_EQ(io->closes,std::size_t{1});
    const auto bytes=read_all(path);
    const auto expected=encode_journal_batch(make_batch(),header());
    CHECK_EQ(bytes.size(),static_cast<std::size_t>(journal_file_header_size)+expected.bytes.size());
    CHECK(std::equal(expected.bytes.begin(),expected.bytes.end(),
        bytes.begin()+static_cast<std::ptrdiff_t>(journal_file_header_size)));
    CHECK_EQ(worker->acknowledge(ack(1,1)).status,JournalAckStatus::NotDurable);
}
TEST_CASE(JOURNAL_WORKER_e2_win32_close_failure_and_unknown_real_file){
    TempDir temp;
    for(int kind=0;kind<2;++kind){
        const auto path=temp.path/(kind==0?"e2-win32-close-failed.journal":"e2-win32-close-unknown.journal");
        auto io=std::make_shared<Win32FaultIo>();
        if(kind==0)io->fail_close=true;
        else io->throw_close=true;
        auto worker=make_worker(path,config(2,io));
        CHECK_EQ(worker->admit(make_batch()).error,JournalAdmissionError::None);
        CHECK(worker->wait_for_processed(1,std::chrono::steady_clock::now()+std::chrono::seconds(5)));
        CHECK_EQ(worker->snapshot().durable,std::uint64_t{1});
        const auto stopped=worker->stop();
        CHECK(!stopped.ok);
        CHECK(stopped.joined);
        CHECK(!stopped.closed);
        CHECK_EQ(stopped.close_result.error,
            kind==0?JournalFileError::CloseFailed:JournalFileError::CloseUnknown);
        CHECK_EQ(stopped.close_result.os_error,Win32FaultIo::injected_close_error);
        CHECK_EQ(stopped.snapshot.state,JournalWorkerState::Faulted);
        CHECK_EQ(stopped.snapshot.durable,std::uint64_t{1});
        CHECK_EQ(io->closes,std::size_t{1});
        CHECK_EQ(worker->acknowledge(ack(1,1)).status,JournalAckStatus::Accepted);
        io->force_close();
    }
}

// ---- C3-E4: resource bounds, sustained run, combined faults ----
TEST_CASE(JOURNAL_WORKER_e4_wire_budget_exact_over_and_recovery){
    const auto wire=encode_journal_batch(make_batch(1,1,0),header()).bytes.size();
    auto io=std::make_shared<FakeIo>();
    auto gate=std::make_shared<BurstGate>();
    auto cfg=config(4,io);
    cfg.admission.max_queued_wire_bytes=wire;
    cfg.after_take_hook=[gate]{gate->enter();};
    auto worker=make_worker("fake.journal",std::move(cfg));
    WorkerStopGuard guard{worker.get()};
    BurstReleaser releaser{gate};
    const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(5);
    gate->enable();
    CHECK_EQ(worker->admit(make_batch(1,1,0)).error,JournalAdmissionError::None);
    CHECK(gate->wait_entered(std::chrono::milliseconds(5000)));
    const auto in_flight=worker->snapshot();
    CHECK_EQ(in_flight.admission.in_flight_wire_bytes,wire);
    CHECK_EQ(in_flight.admission.queued_wire_bytes,std::size_t{0});
    const auto over=worker->admit(make_batch(2,2,1));
    CHECK_EQ(over.error,JournalAdmissionError::CapacityExceeded);
    CHECK(!over.boundary_consumed);
    CHECK_EQ(worker->snapshot().admission.produced_sequence,std::uint64_t{1});
    gate->release();
    CHECK(worker->wait_for_processed(1,deadline));
    CHECK_EQ(worker->snapshot().admission.in_flight_wire_bytes,std::size_t{0});
    CHECK_EQ(worker->admit(make_batch(2,2,1)).error,JournalAdmissionError::None);
    CHECK(worker->wait_for_processed(2,deadline));
    CHECK_EQ(worker->snapshot().durable,std::uint64_t{2});
}
TEST_CASE(JOURNAL_WORKER_e4_memory_budget_exact_over_and_recovery){
    const auto batch=make_batch(1,1,0);
    std::size_t memory=sizeof(JournalBatch)+batch.records.capacity()*sizeof(JournalRecord);
    for(const auto& record:batch.records)memory+=record.payload.capacity();
    auto io=std::make_shared<FakeIo>();
    auto gate=std::make_shared<BurstGate>();
    auto cfg=config(4,io);
    cfg.admission.max_queued_memory_bytes=memory;
    cfg.after_take_hook=[gate]{gate->enter();};
    auto worker=make_worker("fake.journal",std::move(cfg));
    WorkerStopGuard guard{worker.get()};
    BurstReleaser releaser{gate};
    const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(5);
    gate->enable();
    CHECK_EQ(worker->admit(make_batch(1,1,0)).error,JournalAdmissionError::None);
    CHECK(gate->wait_entered(std::chrono::milliseconds(5000)));
    const auto in_flight=worker->snapshot();
    CHECK_EQ(in_flight.admission.in_flight_memory_bytes,memory);
    CHECK_EQ(in_flight.admission.queued_memory_bytes,std::size_t{0});
    const auto over=worker->admit(make_batch(2,2,1));
    CHECK_EQ(over.error,JournalAdmissionError::CapacityExceeded);
    CHECK(!over.boundary_consumed);
    CHECK_EQ(worker->snapshot().admission.produced_sequence,std::uint64_t{1});
    gate->release();
    CHECK(worker->wait_for_processed(1,deadline));
    CHECK_EQ(worker->snapshot().admission.in_flight_memory_bytes,std::size_t{0});
    CHECK_EQ(worker->admit(make_batch(2,2,1)).error,JournalAdmissionError::None);
    CHECK(worker->wait_for_processed(2,deadline));
    CHECK_EQ(worker->snapshot().durable,std::uint64_t{2});
}
TEST_CASE(JOURNAL_WORKER_e4_sustained_bursts_bounded){
    constexpr std::size_t capacity=8;
    constexpr int bursts=20;
    auto io=std::make_shared<FakeIo>();
    auto gate=std::make_shared<BurstGate>();
    auto cfg=config(capacity,io);
    cfg.after_take_hook=[gate]{gate->enter();};
    auto worker=make_worker("fake.journal",std::move(cfg));
    WorkerStopGuard guard{worker.get()};
    BurstReleaser releaser{gate};
    const auto start=std::chrono::steady_clock::now();
    const auto deadline=start+std::chrono::seconds(20);
    std::uint64_t sequence=1;
    std::uint64_t processed_target=0;
    std::uint64_t rejected=0;
    std::uint64_t ack_accepted=0;
    std::size_t peak_queued=0,peak_in_flight=0,peak_wire=0,peak_memory=0;
    std::uint64_t last_version=worker->snapshot().snapshot_version;
    auto admit_one=[&](bool expect_accept){
        const auto result=worker->admit(make_batch(sequence,sequence,sequence-1));
        if(expect_accept){
            CHECK_EQ(result.error,JournalAdmissionError::None);
            ++sequence;
        }else{
            CHECK_EQ(result.error,JournalAdmissionError::QueueFull);
            CHECK(!result.boundary_consumed);
            ++rejected;
        }
    };
    for(int burst=0;burst<bursts;++burst){
        gate->enable();
        admit_one(true);
        CHECK(gate->wait_entered(std::chrono::milliseconds(5000)));
        for(std::size_t i=0;i<capacity;++i)admit_one(true);
        admit_one(false);
        const auto peak=worker->snapshot();
        peak_queued=std::max(peak_queued,peak.admission.queued_batches);
        peak_in_flight=std::max(peak_in_flight,peak.admission.in_flight_batches);
        peak_wire=std::max(peak_wire,peak.admission.queued_wire_bytes+peak.admission.in_flight_wire_bytes);
        peak_memory=std::max(peak_memory,peak.admission.queued_memory_bytes+peak.admission.in_flight_memory_bytes);
        processed_target+=static_cast<std::uint64_t>(capacity+1);
        gate->release();
        CHECK(worker->wait_for_processed(processed_target,deadline));
        const auto drained=worker->snapshot();
        CHECK_EQ(drained.admission.queued_batches,std::size_t{0});
        CHECK_EQ(drained.admission.in_flight_batches,std::size_t{0});
        CHECK_EQ(drained.durable,processed_target);
        CHECK_EQ(drained.last_durable.has_value(),true);
        if(drained.last_durable){
            CHECK_EQ(drained.last_durable->last.value,processed_target);
            const auto acknowledged=worker->acknowledge(
                ack(drained.last_durable->batch.value,drained.last_durable->last.value));
            if(acknowledged.status==JournalAckStatus::Accepted)++ack_accepted;
            CHECK(acknowledged.status==JournalAckStatus::Accepted ||
                  acknowledged.status==JournalAckStatus::Duplicate);
        }
        CHECK(drained.written<=drained.writer_produced);
        CHECK(drained.writer_produced<=drained.admitted_sequence);
        CHECK(drained.snapshot_version>=last_version);
        last_version=drained.snapshot_version;
        CHECK(std::chrono::steady_clock::now()<deadline);
    }
    const auto stopped=worker->stop();
    CHECK(stopped.ok);
    CHECK_EQ(stopped.snapshot.durable,processed_target);
    CHECK_EQ(stopped.snapshot.acknowledged_sequence,processed_target);
    CHECK_EQ(stopped.snapshot.admission.queued_batches,std::size_t{0});
    CHECK_EQ(stopped.snapshot.admission.in_flight_batches,std::size_t{0});
    CHECK_EQ(io->close_calls,std::size_t{1});
    CHECK_EQ(rejected,static_cast<std::uint64_t>(bursts));
    CHECK_EQ(processed_target,
        static_cast<std::uint64_t>(capacity+1)*static_cast<std::uint64_t>(bursts));
    CHECK(peak_queued<=capacity);
    CHECK(peak_in_flight<=std::size_t{1});
    CHECK(peak_wire<=stopped.snapshot.admission.max_queued_wire_bytes);
    CHECK(peak_memory<=stopped.snapshot.admission.max_queued_memory_bytes);
    CHECK_EQ(ack_accepted,static_cast<std::uint64_t>(bursts));
    CHECK((std::chrono::steady_clock::now()-start)<std::chrono::seconds(20));
}
TEST_CASE(JOURNAL_WORKER_e4_queue_full_then_stop_drains){
    constexpr std::size_t capacity=8;
    auto io=std::make_shared<FakeIo>();
    auto gate=std::make_shared<BurstGate>();
    auto cfg=config(capacity,io);
    cfg.after_take_hook=[gate]{gate->enter();};
    auto worker=make_worker("fake.journal",std::move(cfg));
    WorkerStopGuard guard{worker.get()};
    BurstReleaser releaser{gate};
    gate->enable();
    CHECK_EQ(worker->admit(make_batch(1,1,0)).error,JournalAdmissionError::None);
    CHECK(gate->wait_entered(std::chrono::milliseconds(5000)));
    for(std::uint64_t i=2;i<=static_cast<std::uint64_t>(capacity)+1;++i)
        CHECK_EQ(worker->admit(make_batch(i,i,i-1)).error,JournalAdmissionError::None);
    const auto rejected=worker->admit(
        make_batch(static_cast<std::uint64_t>(capacity)+2,
            static_cast<std::uint64_t>(capacity)+2,static_cast<std::uint64_t>(capacity)+1));
    CHECK_EQ(rejected.error,JournalAdmissionError::QueueFull);
    CHECK(!rejected.boundary_consumed);
    gate->release();
    const auto stopped=worker->stop();
    CHECK(stopped.ok);
    CHECK_EQ(stopped.snapshot.processed_batches,static_cast<std::uint64_t>(capacity+1));
    CHECK_EQ(stopped.snapshot.durable,static_cast<std::uint64_t>(capacity+1));
    CHECK_EQ(stopped.snapshot.admission.queued_batches,std::size_t{0});
    CHECK_EQ(stopped.snapshot.admission.in_flight_batches,std::size_t{0});
    CHECK_EQ(io->close_calls,std::size_t{1});
}
TEST_CASE(JOURNAL_WORKER_e4_faulted_stop_for_joins){
    auto io=std::make_shared<FakeIo>();
    io->fail_batch_flush=true;
    auto worker=make_worker("fake.journal",config(2,io));
    CHECK_EQ(worker->admit(make_batch()).error,JournalAdmissionError::None);
    CHECK(!worker->wait_for_processed(1,std::chrono::steady_clock::now()+std::chrono::seconds(5)));
    CHECK_EQ(worker->snapshot().state,JournalWorkerState::Faulted);
    const auto stopped=worker->stop_for(std::chrono::steady_clock::now()+std::chrono::seconds(5));
    CHECK(!stopped.timed_out);
    CHECK(stopped.joined);
    CHECK(stopped.closed);
    CHECK(!stopped.ok);
    CHECK_EQ(stopped.snapshot.state,JournalWorkerState::Faulted);
    CHECK_EQ(io->close_calls,std::size_t{1});
}
