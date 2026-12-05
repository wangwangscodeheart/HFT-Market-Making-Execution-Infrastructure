#include "test.hpp"
#include "p03/journal_worker.hpp"
#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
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
    bool fail_batch_write{};
    bool throw_batch_write{};
    bool fail_batch_flush{};
    bool block_batch_flush{};
    bool fail_close{};
    bool throw_close{};
    std::size_t close_calls{};
    mutable std::mutex mutex;
    std::condition_variable cv;
    bool flush_entered{};
    bool release_flush{};
    detail::JournalIoCreate create_new(const std::filesystem::path&,std::uint32_t& os_error) override {
        os_error=0;
        return {&handle,JournalFileError::None,0};
    }
    bool write(void*,std::span<const std::byte> data,std::size_t& written,std::uint32_t& os_error) override {
        ++writes;
        if(throw_batch_write && writes>1)throw std::bad_alloc();
        if(fail_batch_write && writes>1){written=0;os_error=5;return false;}
        bytes.insert(bytes.end(),data.begin(),data.end());
        written=data.size();
        os_error=0;
        return true;
    }
    bool flush(void*,std::uint32_t& os_error) override {
        ++flushes;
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
};
std::unique_ptr<JournalWorker> make_worker(const std::filesystem::path& path,JournalWorkerConfig cfg){
    auto created=JournalWorker::create_new(path,std::move(cfg));
    CHECK_EQ(created.error,JournalWorkerCreateError::None);
    CHECK_EQ(created.file_error,JournalFileError::None);
    CHECK(created.worker);
    return std::move(created.worker);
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
    CHECK_EQ(before.writer_produced,1U);
    CHECK_EQ(before.written,1U);
    CHECK_EQ(before.durable,0U);
    CHECK_EQ(before.processed_batches,0U);
    CHECK_EQ(before.admission.in_flight_batches,1U);
    io->release();
    CHECK(worker->wait_for_processed(1,std::chrono::steady_clock::now()+std::chrono::seconds(5)));
    const auto after=worker->snapshot();
    CHECK_EQ(after.durable,1U);
    CHECK_EQ(after.processed_batches,1U);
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
    CHECK(!worker->wait_for_processed(1,std::chrono::steady_clock::now()+std::chrono::seconds(5)));
    const auto snapshot=worker->snapshot();
    CHECK_EQ(snapshot.state,JournalWorkerState::Faulted);
    CHECK(snapshot.fault);
    CHECK_EQ(snapshot.written,0U);
    CHECK_EQ(snapshot.durable,0U);
    CHECK_EQ(snapshot.processed_batches,0U);
    CHECK_EQ(snapshot.admission.in_flight_batches,0U);
    CHECK(!worker->shutdown_for_test().ok);
}
TEST_CASE(JOURNAL_WORKER_flush_failure_does_not_publish_durable){
    auto io=std::make_shared<FakeIo>();
    io->fail_batch_flush=true;
    auto worker=make_worker("fake.journal",config(2,io));
    CHECK_EQ(worker->admit(make_batch()).error,JournalAdmissionError::None);
    CHECK(!worker->wait_for_processed(1,std::chrono::steady_clock::now()+std::chrono::seconds(5)));
    const auto snapshot=worker->snapshot();
    CHECK_EQ(snapshot.state,JournalWorkerState::Faulted);
    CHECK(snapshot.fault);
    CHECK_EQ(snapshot.written,1U);
    CHECK_EQ(snapshot.durable,0U);
    CHECK_EQ(snapshot.processed_batches,0U);
    CHECK(!worker->shutdown_for_test().ok);
}
TEST_CASE(JOURNAL_WORKER_bad_alloc_is_fail_closed){
    auto io=std::make_shared<FakeIo>();
    io->throw_batch_write=true;
    auto worker=make_worker("fake.journal",config(2,io));
    CHECK_EQ(worker->admit(make_batch()).error,JournalAdmissionError::None);
    CHECK(!worker->wait_for_processed(1,std::chrono::steady_clock::now()+std::chrono::seconds(5)));
    const auto snapshot=worker->snapshot();
    CHECK_EQ(snapshot.state,JournalWorkerState::Faulted);
    CHECK_EQ(snapshot.written,0U);
    CHECK_EQ(snapshot.durable,0U);
    CHECK(!worker->shutdown_for_test().ok);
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
    CHECK(!worker->wait_for_processed(1,std::chrono::steady_clock::now()+std::chrono::seconds(5)));
    const auto snapshot=worker->snapshot();
    CHECK_EQ(snapshot.state,JournalWorkerState::Faulted);
    CHECK_EQ(snapshot.written,0U);
    CHECK_EQ(snapshot.durable,0U);
    const auto result=worker->stop();
    CHECK(!result.ok);
    CHECK(result.exception);
    CHECK_EQ(result.snapshot.written,0U);
    CHECK_EQ(result.snapshot.durable,0U);
}
