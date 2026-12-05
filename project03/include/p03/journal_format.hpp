#pragma once
#include "p03/journal_facts.hpp"
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <vector>

namespace p03 {
// M1D phase B wire format. This describes bytes and boundary validation only;
// it does not write a file, sync it, or grant dispatch eligibility.
constexpr std::uint32_t journal_wire_version=1;
constexpr std::size_t journal_file_header_size=192;
constexpr std::size_t journal_batch_header_size=208;
constexpr std::size_t journal_record_header_size=32;
constexpr std::size_t journal_batch_trailer_size=64;
constexpr std::uint32_t journal_max_record_payload=1024U*1024U;
constexpr std::uint32_t journal_max_batch_bytes=16U*1024U*1024U;
constexpr std::uint32_t journal_max_records_per_batch=4096;

struct JournalLimits {
    std::uint32_t max_record_payload{journal_max_record_payload};
    std::uint32_t max_batch_bytes{journal_max_batch_bytes};
    std::uint32_t max_records_per_batch{journal_max_records_per_batch};
};

enum class JournalFormatError : std::uint8_t {
    None,InvalidMagic,UnsupportedVersion,UnsupportedFlags,InvalidLength,IntegerOverflow,EmptyBatch,TooManyRecords,
    PayloadTooLarge,BatchTooLarge,InvalidRecordType,InvalidSequence,WrongIdentity,ChecksumMismatch,Truncated
};
enum class JournalRecordType : std::uint16_t {
    TxInput=1,TxDecision=2,DispatchIntent=3,ReservationDelta=4,StateDigest=5,RecoveryMarker=6
};

struct JournalRecord {
    JournalRecordType type{JournalRecordType::TxInput};
    std::uint16_t schema_version{1};
    JournalSequence sequence;
    std::vector<std::byte> payload;
};
struct JournalBatch {
    JournalIdentity writer;
    JournalBatchNumber batch;
    JournalSequence previous_last;
    std::vector<JournalRecord> records;
};

struct JournalFileHeader {
    JournalId journal;
    WriterEpoch created_writer_epoch;
    std::uint32_t max_record_payload{journal_max_record_payload};
    std::uint32_t max_batch_bytes{journal_max_batch_bytes};
};
struct JournalFileHeaderResult {JournalFormatError error{JournalFormatError::None};JournalFileHeader header;};
[[nodiscard]] JournalLimits journal_limits(const JournalFileHeader&) noexcept;
[[nodiscard]] JournalFormatError validate_journal_file_header(const JournalFileHeader&) noexcept;
[[nodiscard]] std::vector<std::byte> encode_journal_file_header(const JournalFileHeader&);
[[nodiscard]] JournalFileHeaderResult decode_journal_file_header(std::span<const std::byte>);
[[nodiscard]] JournalFormatError validate_journal_batch(const JournalBatch&,const JournalFileHeader&) noexcept;
[[nodiscard]] std::optional<JournalBatchBoundary> journal_batch_boundary(const JournalBatch&,const JournalFileHeader&) noexcept;
[[nodiscard]] std::uint32_t journal_crc32(std::span<const std::byte>) noexcept;

struct JournalBatchEncodeResult {
    JournalFormatError error{JournalFormatError::None};
    std::vector<std::byte> bytes;
    JournalBatchBoundary boundary;
};
[[nodiscard]] JournalBatchEncodeResult encode_journal_batch(const JournalBatch&,const JournalFileHeader&);
struct JournalBatchDecodeResult {
    JournalFormatError error{JournalFormatError::None};
    JournalBatch batch;
    JournalBatchBoundary boundary;
    std::size_t consumed{};
};
[[nodiscard]] JournalBatchDecodeResult decode_journal_batch(std::span<const std::byte>,const JournalFileHeader&);
} // namespace p03
