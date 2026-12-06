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
class JournalWorker;
struct JournalWorkerConfig {
    JournalAdmissionConfig admission;
    // Test-only seam; null means real Win32 JournalFileIo.
    std::shared_ptr<detail::JournalFileIo> io;
    // Deterministic test seam; empty in production.
    std::function<void()> after_take_hook;
    std::function<void()> before_take_hook;
    std::function<void(JournalWorker&)> fault_hook;
    // Deterministic sync->publish seam (C3-D2); empty in production.
    std::function<void()> before_durable_publish_hook;
    // Deterministic publish-prepare failure seam (C3-D P1-1); empty in production.
    // Invoked outside the state lock before each Boundary prepare; may throw.
    std::function<void(unsigned)> publish_prepare_hook;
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
    // C3-D2 published prefix. Appended fields only; no independent admitted source.
    std::uint64_t snapshot_version{};
    JournalIdentity identity;
    std::uint64_t admitted_sequence{};
    std::uint64_t acknowledged_sequence{};
    std::optional<JournalBatchBoundary> last_written;
    std::optional<JournalBatchBoundary> last_durable;
    std::optional<JournalBatchBoundary> last_acknowledged;
};
struct JournalWorkerAckResult {
    JournalAckStatus status{JournalAckStatus::InvalidBoundary};
    JournalWorkerState state{JournalWorkerState::Running};
    std::uint64_t acknowledged_sequence{};
    std::uint64_t snapshot_version{};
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
    JournalWorkerAckResult acknowledge(const JournalDurabilityAcknowledgement&);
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
    void fail_closed(JournalWriterFault,std::exception_ptr={}) noexcept;
    void run() noexcept;
    void publish_writer(const JournalWriterSnapshot&);
    void set_fault_locked(JournalWriterFault) noexcept;
    JournalFile file_;
    JournalFileSink sink_;
    JournalWriter writer_;
    JournalIdentity identity_;
    JournalAdmissionQueue admission_;
    WorkSignal wake_;
    std::function<void()> after_take_hook_;
    std::function<void()> before_take_hook_;
    std::function<void(JournalWorker&)> fault_hook_;
    std::function<void()> before_durable_publish_hook_;
    std::function<void(unsigned)> publish_prepare_hook_;
    std::future<void> worker_;
    mutable std::mutex state_mutex_;
    std::condition_variable state_cv_;
    JournalWorkerState state_{JournalWorkerState::Running};
    JournalWorkerStopPhase phase_{JournalWorkerStopPhase::None};
    std::uint64_t writer_produced_{},written_{},durable_{},processed_{};
    std::uint64_t acknowledged_sequence_{};
    std::uint64_t snapshot_version_{};
    std::size_t worker_in_flight_{},max_in_flight_{};
    std::optional<JournalBatchBoundary> last_written_,last_durable_,last_acknowledged_;
    std::optional<JournalWriterFault> fault_;
    std::exception_ptr worker_exception_;
    std::mutex stop_mutex_;
    bool stop_started_{};
    std::optional<JournalWorkerStopResult> stop_result_;
    JournalFileResult close_result_;
    std::atomic<bool> observed_{false};
};
}
