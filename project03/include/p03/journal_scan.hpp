#pragma once
#include "p03/journal_format.hpp"
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <span>

namespace p03 {
// Read-only scan contract. It reports only facts validated from the bytes it read;
// it never writes, truncates, repairs, reconstructs ACK/durable, or grants dispatch.
struct JournalScanLimits {
    std::size_t max_file_bytes{64U*1024U*1024U};
};
enum class JournalScanStatus : std::uint8_t {
    Clean,             // valid header, >=1 complete batch, EOF exactly at a batch end
    Empty,             // valid header, no batch
    TailIncomplete,    // verified prefix + final structurally truncated batch/record
    InvalidHeader,
    Corrupt,
    SequenceGap,
    DuplicateSequence,
    SequenceConflict,
    IdentityMismatch,
    EpochMismatch,
    FileTooLarge,
    ReadFailed,
    ZeroProgress,
    AllocationFailure,
    UnstableInput,
    OffsetOverflow
};
enum class JournalScanTail : std::uint8_t { None,IncompleteFinal,Corruption,Unknown };
struct JournalScanFailure {
    JournalFormatError format_error{JournalFormatError::None};
    std::size_t offset{};      // offset of the first anomaly (or 0 for I/O failures)
    std::uint32_t os_error{};  // real OS error for I/O failures
};
struct JournalScanResult {
    JournalScanStatus status{JournalScanStatus::InvalidHeader};
    bool header_ok{};
    JournalIdentity identity;  // header identity (valid only if header_ok)
    std::uint64_t verified_sequence{};  // last verified batch lastSeq; 0 if no verified batch
    std::optional<JournalBatchBoundary> last_verified_boundary; // verified prefix only
    std::size_t verified_batches{};
    std::size_t complete_bytes{};  // header + verified batches
    std::size_t scanned_bytes{};
    JournalScanTail tail{JournalScanTail::Unknown};
    std::optional<JournalScanFailure> first_failure;
    bool r2_eligible{};            // Clean/Empty/TailIncomplete only; never dispatch/durable/ACK
};
// Pure in-memory scan; no I/O. Allocations are bounded by limits/format maxima.
[[nodiscard]] JournalScanResult journal_scan_bytes(std::span<const std::byte>,const JournalScanLimits& = {});
// Exclusive read-only file scan: opens with GENERIC_READ and share mode 0, reads at most
// limits.max_file_bytes, and re-checks file size/last-write time before returning facts.
[[nodiscard]] JournalScanResult journal_scan_file(const std::filesystem::path&,const JournalScanLimits& = {});
namespace detail {
// Test-only read seam; the production path uses the real Win32 source in journal_scan.cpp.
class JournalScanSource {
public:
    virtual ~JournalScanSource()=default;
    virtual bool size(std::uint64_t& bytes,std::uint32_t& os_error)=0;
    virtual bool read(std::span<std::byte> buffer,std::size_t& read,std::uint32_t& os_error)=0;
    virtual bool stable()=0;
};
[[nodiscard]] JournalScanResult journal_scan_source(JournalScanSource&,const JournalScanLimits&);
} // namespace detail
} // namespace p03
