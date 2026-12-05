#pragma once
#include "p03/journal_admission.hpp"
#include "p03/journal_file.hpp"
#include "p03/journal_file_sink.hpp"
#include "p03/journal_writer.hpp"
#include "p03/work_signal.hpp"
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <filesystem>
#include <functional>
#include <future>
#include <memory>
#include <mutex>
#include <optional>

namespace p03 {
enum class JournalWorkerState : std::uint8_t {Running,Stopped,Faulted};
enum class JournalWorkerStopPhase : std::uint8_t {
    None,ClosingAdmission,Draining,FinalSync,ClosingFile,Joined,Failed
};
enum class JournalWorkerCreateError : std::uint8_t {
    None,FileCreateFailed,InvalidConfig,ThreadStartFailed,InternalFailure
};
struct JournalWorkerConfig {
    JournalAdmissionConfig admission;
    // Test-only seam; null means real Win32 JournalFileIo.
    std::shared_ptr<detail::JournalFileIo> io;
    // Deterministic test seam; empty in production.
    std::function<void()> after_take_hook;
};
struct JournalWorkerSnapshot {
    JournalWorkerState state{JournalWorkerState::Running};
    JournalAdmissionSnapshot admission;
    std::uint64_t writer_produced{};
    std::uint64_t written{};
    std::uint64_t durable{};
    std::uint64_t processed_batches{};
    std::size_t max_in_flight{};
    std::optional<JournalWriterFault> fault;
    JournalWorkerStopPhase phase{JournalWorkerStopPhase::None};
};
class JournalWorker;
struct JournalWorkerCreateResult {
    JournalWorkerCreateError error{JournalWorkerCreateError::None};
    JournalFileError file_error{JournalFileError::None};
    std::uint32_t os_error{};
    std::unique_ptr<JournalWorker> worker;
};
struct JournalWorkerStopResult {
    bool ok{};
    bool timed_out{};
    bool joined{};
    bool closed{};
    JournalFileResult close_result;
    std::exception_ptr exception;
    JournalWorkerSnapshot snapshot;
};
class JournalWorker {
public:
    static JournalWorkerCreateResult create_new(std::filesystem::path,JournalWorkerConfig);
    ~JournalWorker() noexcept;
    JournalWorker(const JournalWorker&)=delete;
    JournalWorker& operator=(const JournalWorker&)=delete;
    JournalAdmissionResult admit(JournalBatch);
    [[nodiscard]] JournalWorkerSnapshot snapshot() const;
    bool wait_for_processed(std::size_t count,std::chrono::steady_clock::time_point deadline);
    JournalWorkerStopResult stop();
    JournalWorkerStopResult stop_for(std::chrono::steady_clock::time_point deadline);
    JournalWorkerStopResult shutdown_for_test();
private:
    JournalWorker(JournalFile,JournalWorkerConfig);
    void start();
    void begin_stop();
    JournalWorkerStopResult finish_stop(bool timed_out);
    void run() noexcept;
    void publish_writer_locked(const JournalWriterSnapshot&) noexcept;
    void set_fault_locked(JournalWriterFault) noexcept;
    JournalFile file_;
    JournalFileSink sink_;
    JournalWriter writer_;
    JournalAdmissionQueue admission_;
    WorkSignal wake_;
    std::function<void()> after_take_hook_;
    std::future<void> worker_;
    mutable std::mutex state_mutex_;
    std::condition_variable state_cv_;
    JournalWorkerState state_{JournalWorkerState::Running};
    JournalWorkerStopPhase phase_{JournalWorkerStopPhase::None};
    std::uint64_t writer_produced_{},written_{},durable_{},processed_{};
    std::size_t worker_in_flight_{},max_in_flight_{};
    std::optional<JournalWriterFault> fault_;
    std::exception_ptr worker_exception_;
    std::mutex stop_mutex_;
    bool stop_started_{};
    std::optional<JournalWorkerStopResult> stop_result_;
    JournalFileResult close_result_;
    std::atomic<bool> observed_{false};
};
}
