#pragma once
#include "p03/core.hpp"
#include "p03/journal_format.hpp"
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <vector>

namespace p03 {
// R2-B0 schema v1. This codec only converts business facts to/from payload bytes;
// it never writes a journal, starts a worker, replays CoreState, or grants dispatch.
inline constexpr std::uint16_t business_journal_schema_version=1;
inline constexpr std::size_t business_journal_string_max=128;
inline constexpr std::size_t business_journal_marker_max=64U*1024U;
inline constexpr std::size_t business_journal_payload_max=1024U*1024U;
inline constexpr std::size_t business_journal_calendar_windows_max=256;
inline constexpr std::size_t business_journal_coverage_max=4096;

enum class BusinessEventKind : std::uint16_t {
    SubmitOrder=1,ReferenceMark=2,WorkingReport=3,CumulativeReport=4,TerminalReport=5,
    TradeReport=6,RequestCancel=7,CancelReport=8,OrderTimeout=9,KillRequested=10,
    DayBoundary=11,ObservePosition=12,ObserveSettlement=13,ObserveFunds=14,
    RequestFutureOperation=15,LocalRuntimeFault=16
};
enum class BusinessRecordKind : std::uint16_t {
    TxInput=1,TxDecision=2,StateDigest=5,RecoveryMarker=6
};
enum class BusinessCodecError : std::uint8_t {
    None,UnsupportedSchemaVersion,UnknownRecordType,UnknownEventKind,TruncatedPayload,
    InvalidLength,InvalidEnum,InvalidField,TrailingBytes,LimitExceeded,ArithmeticOverflow,
    AllocationFailure,IdentityMismatch
};
struct BusinessInput {
    BusinessEvent event;
    LogicalTime logical_time{};
    std::uint64_t event_seq{};
};
struct BusinessDecision {
    std::uint64_t event_seq{};
    StepResult result;
    std::uint64_t input_batch{};
    std::uint64_t input_last_sequence{};
};
struct BusinessStateDigest {
    std::uint64_t through_event_seq{};
    std::uint64_t core_sequence{};
    std::uint32_t canonical_crc32{};
    std::uint64_t canonical_size{};
    std::uint32_t config_digest{};
    TradingDay trading_day{};
    std::uint64_t anchor_epoch{};
};
struct BusinessRecoveryMarker {
    std::uint64_t run_id{};
    CoreConfig config; // must be constructed explicitly (TradingCalendar has no default ctor)
    std::uint64_t initial_event_seq{1};
    std::uint32_t initial_canonical_crc32{};
    std::uint32_t config_digest{};
    std::uint64_t recovery_epoch{};
    std::uint64_t loss_generation{};
    std::uint64_t latch_version{};
};
struct BusinessEncodeResult {
    BusinessCodecError error{BusinessCodecError::None};
    std::vector<std::byte> bytes;
};
struct BusinessInputDecodeResult {
    BusinessCodecError error{BusinessCodecError::None};
    std::optional<BusinessInput> value;
};
struct BusinessDecisionDecodeResult {
    BusinessCodecError error{BusinessCodecError::None};
    std::optional<BusinessDecision> value;
};
struct BusinessStateDigestDecodeResult {
    BusinessCodecError error{BusinessCodecError::None};
    std::optional<BusinessStateDigest> value;
};
struct BusinessRecoveryMarkerDecodeResult {
    BusinessCodecError error{BusinessCodecError::None};
    std::optional<BusinessRecoveryMarker> value;
};

[[nodiscard]] BusinessEncodeResult encode_business_input(const BusinessInput&);
[[nodiscard]] BusinessInputDecodeResult decode_business_input(std::span<const std::byte>);
[[nodiscard]] BusinessEncodeResult encode_business_decision(const BusinessDecision&);
[[nodiscard]] BusinessDecisionDecodeResult decode_business_decision(std::span<const std::byte>);
[[nodiscard]] BusinessEncodeResult encode_business_state_digest(const BusinessStateDigest&);
[[nodiscard]] BusinessStateDigestDecodeResult decode_business_state_digest(std::span<const std::byte>);
[[nodiscard]] BusinessEncodeResult encode_business_recovery_marker(const BusinessRecoveryMarker&);
[[nodiscard]] BusinessRecoveryMarkerDecodeResult decode_business_recovery_marker(std::span<const std::byte>);

// Canonical config bytes + CRC32 (non-cryptographic) used by the marker/digest.
struct BusinessConfigDecodeResult {
    BusinessCodecError error{BusinessCodecError::None};
    std::optional<CoreConfig> value;
};
[[nodiscard]] BusinessEncodeResult encode_business_config(const CoreConfig&);
[[nodiscard]] BusinessConfigDecodeResult decode_business_config(std::span<const std::byte>);
[[nodiscard]] std::uint32_t business_config_crc32(const CoreConfig&) noexcept;
} // namespace p03
