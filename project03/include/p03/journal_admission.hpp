#pragma once
#include "p03/bounded_queue.hpp"
#include "p03/journal_format.hpp"
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <optional>
#include <utility>
#include <vector>

namespace p03 {
struct JournalAdmissionConfig {
    JournalFileHeader header;
    JournalIdentity writer;
    std::size_t queue_capacity{64};
    std::size_t max_queued_wire_bytes{journal_max_batch_bytes};
    std::size_t max_queued_memory_bytes{journal_max_batch_bytes};
};
enum class JournalAdmissionError : std::uint8_t {
    None,QueueFull,CapacityExceeded,Stopped,Poisoned,InvalidBatch,WrongWriter,
    SequenceMismatch,CounterExhausted,AllocationFailure,InternalFailure
};
struct JournalQueuedBatch {
    JournalBatch batch;
    std::size_t wire_bytes{};
    std::size_t memory_bytes{};
    std::uint64_t token{};
    JournalQueuedBatch(JournalBatch b,std::size_t wire,std::size_t memory,std::uint64_t token=0)
        :batch(std::move(b)),wire_bytes(wire),memory_bytes(memory),token(token){}
    JournalQueuedBatch(const JournalQueuedBatch&)=delete;
    JournalQueuedBatch& operator=(const JournalQueuedBatch&)=delete;
    JournalQueuedBatch(JournalQueuedBatch&&) noexcept=default;
    JournalQueuedBatch& operator=(JournalQueuedBatch&&) noexcept=default;
};
struct JournalAdmissionResult {
    JournalAdmissionError error{JournalAdmissionError::None};
    JournalFormatError format{JournalFormatError::None};
    bool accepted{};
    bool boundary_consumed{};
    bool retryable{};
    JournalBatchBoundary boundary;
    std::uint64_t produced_sequence{};
    std::optional<JournalQueuedBatch> rejected;
};
struct JournalAdmissionSnapshot {
    bool accepting{true},closed{},poisoned{},counter_exhausted{};
    std::uint64_t produced_sequence{};
    JournalBatchNumber next_batch{1};
    std::optional<JournalBatchBoundary> last_accepted;
    std::size_t queued_batches{},in_flight_batches{};
    std::size_t queued_wire_bytes{},queued_memory_bytes{};
    std::size_t in_flight_wire_bytes{},in_flight_memory_bytes{};
    std::size_t max_pending_batches{},max_queued_wire_bytes{},max_queued_memory_bytes{};
    QueueSnapshot queue;
    std::uint64_t accepted_count{},queue_full_count{},capacity_rejected_count{};
    std::uint64_t stopped_rejected_count{},invalid_rejected_count{};
};
class JournalAdmissionQueue {
#ifdef P03_TESTING
    friend struct JournalAdmissionTestPeer;
#endif
public:
    explicit JournalAdmissionQueue(JournalAdmissionConfig);
    JournalAdmissionQueue(const JournalAdmissionQueue&)=delete;
    JournalAdmissionQueue& operator=(const JournalAdmissionQueue&)=delete;
    JournalAdmissionResult admit(JournalBatch batch);
    QueuePop<JournalQueuedBatch> try_take();
    bool complete(JournalQueuedBatch&& batch) noexcept;
    void close() noexcept;
    [[nodiscard]] JournalAdmissionSnapshot snapshot() const;
private:
    void poison_locked() noexcept;
    JournalAdmissionConfig config_;
    BoundedQueue<JournalQueuedBatch> queue_;
    mutable std::mutex mutex_;
    bool accepting_{true},closed_{false},poisoned_{false},counter_exhausted_{false};
    std::uint64_t produced_sequence_{};
    JournalBatchNumber next_batch_{1};
    std::optional<JournalBatchBoundary> last_accepted_;
    std::size_t queued_batches_{},in_flight_batches_{};
    std::size_t queued_wire_bytes_{},queued_memory_bytes_{};
    std::size_t in_flight_wire_bytes_{},in_flight_memory_bytes_{};
    std::size_t max_pending_batches_{};
    struct InFlight {std::uint64_t token{};std::size_t wire_bytes{};std::size_t memory_bytes{};};
    std::vector<InFlight> in_flight_;
    std::uint64_t next_token_{1};
    std::uint64_t accepted_count_{},queue_full_count_{},capacity_rejected_count_{};
    std::uint64_t stopped_rejected_count_{},invalid_rejected_count_{};
};
}
