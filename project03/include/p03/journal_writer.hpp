#pragma once
#include "p03/journal_format.hpp"
#include <cstdint>
#include <optional>
#include <span>

namespace p03 {
// Phase B sequential writer. It proves byte production and short-write handling
// only. It has no file, fsync, durable/ack prefix, worker thread or dispatch right.
struct JournalWriteResult {std::size_t written{};std::int32_t error{};bool failed{};};
class JournalSink {
public:
    virtual ~JournalSink()=default;
    virtual JournalWriteResult write(std::span<const std::byte>)=0;
};
struct JournalSyncResult {bool synced{};std::int32_t io_error{};};
class JournalSyncSink : public JournalSink {
public:
    virtual JournalSyncResult sync()=0;
    [[nodiscard]] virtual bool ready() const noexcept=0;
};
enum class JournalAppendError : std::uint8_t {
    None,Poisoned,InvalidBatch,WrongWriter,SequenceMismatch,WriteFailed,NoProgress,SinkContract,
    SinkException,AllocationFailure,InternalFailure,CounterExhausted,SyncFailed
};
enum class JournalSyncError : std::uint8_t {
    None,Unsupported,Poisoned,NotReady,SyncFailed,SinkException,AllocationFailure,InternalFailure
};
enum class JournalAckStatus : std::uint8_t {
    Accepted,Duplicate,Stale,WrongIdentity,WrongEpoch,InvalidBoundary,NotDurable,FutureBoundary
};
enum class JournalWriterState : std::uint8_t {Healthy,Poisoned,Exhausted};
struct JournalWriterFault {
    JournalAppendError error{JournalAppendError::None};
    JournalFormatError format{JournalFormatError::None};
    bool io{};
    std::int32_t io_error{};
    std::uint64_t batch{};
    std::uint64_t sequence{};
    std::size_t offset{};
};
struct JournalWriterConfig {
    JournalIdentity writer;
    std::size_t max_zero_progress_retries{3};
    JournalFileHeader header; // authoritative limits/source identity
};
struct JournalAppendResult {
    JournalAppendError error{JournalAppendError::None};
    JournalFormatError format{JournalFormatError::None};
    bool written{};
    JournalBatchBoundary boundary;
    std::uint64_t produced_sequence{};
    std::uint64_t written_sequence{};
};
struct JournalDurableResult {
    JournalSyncError error{JournalSyncError::None};
    JournalWriterState state{JournalWriterState::Healthy};
    bool synced{};
    std::uint64_t produced_sequence{};
    std::uint64_t written_sequence{};
    std::uint64_t durable_sequence{};
};
struct JournalAckResult {
    JournalAckStatus status{JournalAckStatus::InvalidBoundary};
    JournalWriterState state{JournalWriterState::Healthy};
    std::uint64_t acknowledged_sequence{};
};
struct JournalWriterSnapshot {
    JournalWriterState state{JournalWriterState::Healthy};
    std::uint64_t produced_sequence{};
    std::uint64_t written_sequence{};
    std::uint64_t durable_sequence{};
    std::uint64_t acknowledged_sequence{};
    JournalBatchNumber next_batch{1};
    std::optional<JournalBatchBoundary> last_written;
    std::optional<JournalBatchBoundary> last_durable;
    std::optional<JournalBatchBoundary> last_acknowledged;
    std::optional<JournalWriterFault> fault;
};
class JournalWriter {
#ifdef P03_TESTING
    friend struct JournalWriterTestPeer; // private test seam, compiled only into the test library
#endif
public:
    JournalWriter(JournalSink&,JournalWriterConfig);
    JournalWriter(JournalSyncSink&,JournalWriterConfig);
    JournalAppendResult append(JournalBatch);
    JournalDurableResult sync_durable();
    JournalAckResult acknowledge(const JournalDurabilityAcknowledgement&);
    [[nodiscard]] JournalWriterSnapshot snapshot() const;
private:
    JournalAppendResult fail(JournalAppendError,JournalFormatError,std::uint64_t,std::uint64_t,std::size_t,bool=false,std::int32_t=0) noexcept;
    JournalDurableResult fail_sync(JournalSyncError,JournalAppendError,bool=false,std::int32_t=0) noexcept;
    JournalSink& sink_;const JournalWriterConfig config_;
    JournalSyncSink* sync_sink_{};
    JournalWriterState state_{JournalWriterState::Healthy};
    std::uint64_t produced_sequence_{},written_sequence_{},durable_sequence_{},acknowledged_sequence_{};
    JournalBatchNumber next_batch_{1};
    std::optional<JournalBatchBoundary> last_written_,last_durable_,last_acknowledged_;
    std::optional<JournalWriterFault> fault_;
};
} // namespace p03
