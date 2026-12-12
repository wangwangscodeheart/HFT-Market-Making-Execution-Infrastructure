#pragma once
// R2-B4B cross-process recovery test support. This header is shared by the
// producer child, the recovery child and the test controller. It contains only
// deterministic fixture/script values and plain text evidence codecs. It does
// not write a journal, replay a journal, or grant any recovery/send permission.
#include "p03/business_journal_codec.hpp"
#include "p03/core.hpp"
#include "p03/core_replay.hpp"
#include "p03/journal_format.hpp"
#include "p03/journal_scan.hpp"
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

namespace r2b4b {

using namespace p03;

inline constexpr std::uint64_t fixture_instance = 7;
inline constexpr std::uint64_t fixture_run_id = 1;
inline constexpr int fixture_day_ymd = 20261206;

inline TradingDay fixture_day() { return TradingDay{fixture_day_ymd}; }

// Deterministic fixture shared by producer, recovery and controller. The values
// are test constants, not a trusted production identity source.
inline CoreConfig config() {
    Contract contract{"rb2701", "RB", "SHFE", "contract.v1", fixture_day(),
                      3900, 4100, 1, 1, 10, 1, true};
    TradingCalendar calendar("cal.v1", {{fixture_day(), 0, 86400, fixture_day()}});
    PositionAnchor anchor{"acct", "rb2701", fixture_day(), 1, "fixture.day.v1",
                          {1, 2, 3, 4}};
    RiskLimits risk;
    risk.max_mark_age = 1'000'000;
    return CoreConfig{fixture_instance, 1, contract, std::move(calendar), anchor,
                      risk, CapacityLimits{}, StrategyId{"fixture.default.strategy"},
                      TradeEvidenceMode::Fixture};
}

inline CoreConfig alternate_config() {
    CoreConfig value = config();
    value.instance = fixture_instance + 1;
    return value;
}

inline JournalIdentity expected_identity() {
    return JournalIdentity{JournalId{"p03.journal." + std::to_string(fixture_instance)},
                           WriterEpoch{1}};
}

inline EvidenceStamp evidence_stamp() {
    return EvidenceStamp{EvidenceOrigin::LocalFixture, "fixture.trade", 1,
                         std::uint64_t{5}, true};
}

inline EvidenceHeader evidence_header(OrderId order) {
    return EvidenceHeader{order, "acct", fixture_day(), evidence_stamp()};
}

inline BusinessEvent reference_mark(Ticks price) { return ReferenceMark{price}; }

inline BusinessEvent submit_order_event() {
    SubmitOrder value;
    value.intent = {"acct", "rb2701", fixture_day(), Side::Buy, Offset::Open,
                    4000, 3};
    value.session = {fixture_day(), 36000, fixture_day()};
    value.client_id = ClientOrderId{"cli", "c1"};
    value.strategy = StrategyId{"fixture.default.strategy"};
    return value;
}

// Main script: three deterministic business transactions. The third event needs
// the OrderId produced by the second step; the producer obtains it from the real
// Coordinator StepResult. The controller independently obtains the same id from
// an isolated CoreLoop.
inline std::vector<BusinessEvent> main_events() {
    CoreLoop core(config());
    (void)core.step(reference_mark(500), 1000);
    const auto submit = core.step(submit_order_event(), 2000);
    const OrderId order = submit.order.value_or(OrderId{fixture_instance, 1});
    std::vector<BusinessEvent> events;
    events.push_back(reference_mark(500));
    events.push_back(submit_order_event());
    events.push_back(WorkingReport{evidence_header(order)});
    return events;
}

inline std::vector<LogicalTime> main_times() {
    return std::vector<LogicalTime>{1000, 2000, 3000};
}

inline std::vector<BusinessEvent> single_events() {
    return std::vector<BusinessEvent>{reference_mark(500)};
}

inline std::vector<LogicalTime> single_times() { return std::vector<LogicalTime>{1000}; }

// core_sequence == 0 case: event 1 advances the core sequence; event 2 is an
// OutOfOrderTime early return that advances ingress but leaves core_sequence 0.
inline std::vector<BusinessEvent> core_sequence_zero_events() {
    return std::vector<BusinessEvent>{reference_mark(500), reference_mark(4001)};
}

inline std::vector<LogicalTime> core_sequence_zero_times() {
    return std::vector<LogicalTime>{1000, 500};
}

inline std::string hex_encode(std::string_view input) {
    static constexpr char digits[] = "0123456789abcdef";
    std::string output;
    output.reserve(input.size() * 2);
    for (const unsigned char byte : input) {
        output.push_back(digits[(byte >> 4U) & 0x0FU]);
        output.push_back(digits[byte & 0x0FU]);
    }
    return output;
}

inline std::string hex_decode(std::string_view input) {
    const auto value = [](char ch) -> int {
        if (ch >= '0' && ch <= '9') return ch - '0';
        if (ch >= 'a' && ch <= 'f') return ch - 'a' + 10;
        if (ch >= 'A' && ch <= 'F') return ch - 'A' + 10;
        return -1;
    };
    if (input.size() % 2U != 0U) return {};
    std::string output;
    output.reserve(input.size() / 2U);
    for (std::size_t index = 0; index < input.size(); index += 2U) {
        const int high = value(input[index]);
        const int low = value(input[index + 1U]);
        if (high < 0 || low < 0) return {};
        output.push_back(static_cast<char>((high << 4U) | low));
    }
    return output;
}

inline std::string bool_text(bool value) { return value ? "1" : "0"; }

inline bool parse_bool(std::string_view value) {
    return value == "1" || value == "true";
}

inline std::uint64_t parse_u64(const std::unordered_map<std::string, std::string>& values,
                               const std::string& key, std::uint64_t fallback = 0) {
    const auto found = values.find(key);
    if (found == values.end() || found->second.empty()) return fallback;
    try {
        return std::stoull(found->second);
    } catch (...) {
        return fallback;
    }
}

inline int parse_int(const std::unordered_map<std::string, std::string>& values,
                     const std::string& key, int fallback = 0) {
    return static_cast<int>(parse_u64(values, key, static_cast<std::uint64_t>(fallback)));
}

inline std::string parse_text(const std::unordered_map<std::string, std::string>& values,
                              const std::string& key) {
    const auto found = values.find(key);
    return found == values.end() ? std::string{} : found->second;
}

inline bool parse_flag(const std::unordered_map<std::string, std::string>& values,
                       const std::string& key) {
    return parse_bool(parse_text(values, key));
}

inline std::unordered_map<std::string, std::string> parse_lines(const std::string& text) {
    std::unordered_map<std::string, std::string> values;
    std::size_t offset = 0;
    while (offset < text.size()) {
        const auto end = text.find('\n', offset);
        const std::string line = text.substr(offset, end == std::string::npos
                                                         ? std::string::npos
                                                         : end - offset);
        const auto equals = line.find('=');
        if (equals != std::string::npos) {
            values[line.substr(0, equals)] = line.substr(equals + 1);
        }
        if (end == std::string::npos) break;
        offset = end + 1;
    }
    return values;
}

// Producer-side evidence. It records what the old process observed. It is not a
// Journal record and is never read by the recovery child.
struct Sidecar {
    std::string scenario;
    std::uint64_t completed_events{};
    std::uint64_t completed_steps{};
    std::uint64_t completed_digests{};
    bool checkpoint_present{};
    std::string checkpoint_stage;
    std::uint64_t checkpoint_event_seq{};
    bool input_durable{};
    bool input_acknowledged{};
    bool step_applied{};
    bool decision_durable{};
    bool state_digest_durable{};
    std::uint64_t checkpoint_core_sequence{};
    std::uint64_t checkpoint_ingress_sequence{};
    std::string checkpoint_canonical;
    std::string final_canonical;
    std::uint64_t final_event_seq{};
    std::uint64_t final_core_sequence{};
    std::uint64_t final_ingress_sequence{};
    std::string error;
};

inline std::string serialize_sidecar(const Sidecar& value) {
    std::string output;
    const auto line = [&output](const std::string& key, const std::string& text) {
        output += key;
        output += '=';
        output += text;
        output += '\n';
    };
    line("sidecar_version", "1");
    line("scenario", value.scenario);
    line("completed_events", std::to_string(value.completed_events));
    line("completed_steps", std::to_string(value.completed_steps));
    line("completed_digests", std::to_string(value.completed_digests));
    line("checkpoint_present", bool_text(value.checkpoint_present));
    line("checkpoint_stage", value.checkpoint_stage);
    line("checkpoint_event_seq", std::to_string(value.checkpoint_event_seq));
    line("checkpoint_input_durable", bool_text(value.input_durable));
    line("checkpoint_input_acknowledged", bool_text(value.input_acknowledged));
    line("checkpoint_step_applied", bool_text(value.step_applied));
    line("checkpoint_decision_durable", bool_text(value.decision_durable));
    line("checkpoint_state_digest_durable", bool_text(value.state_digest_durable));
    line("checkpoint_core_sequence", std::to_string(value.checkpoint_core_sequence));
    line("checkpoint_ingress_sequence", std::to_string(value.checkpoint_ingress_sequence));
    line("checkpoint_canonical_hex", hex_encode(value.checkpoint_canonical));
    line("final_canonical_hex", hex_encode(value.final_canonical));
    line("final_event_seq", std::to_string(value.final_event_seq));
    line("final_core_sequence", std::to_string(value.final_core_sequence));
    line("final_ingress_sequence", std::to_string(value.final_ingress_sequence));
    line("error", value.error);
    return output;
}

inline Sidecar parse_sidecar(const std::string& text) {
    const auto values = parse_lines(text);
    Sidecar result;
    result.scenario = parse_text(values, "scenario");
    result.completed_events = parse_u64(values, "completed_events");
    result.completed_steps = parse_u64(values, "completed_steps");
    result.completed_digests = parse_u64(values, "completed_digests");
    result.checkpoint_present = parse_flag(values, "checkpoint_present");
    result.checkpoint_stage = parse_text(values, "checkpoint_stage");
    result.checkpoint_event_seq = parse_u64(values, "checkpoint_event_seq");
    result.input_durable = parse_flag(values, "checkpoint_input_durable");
    result.input_acknowledged = parse_flag(values, "checkpoint_input_acknowledged");
    result.step_applied = parse_flag(values, "checkpoint_step_applied");
    result.decision_durable = parse_flag(values, "checkpoint_decision_durable");
    result.state_digest_durable = parse_flag(values, "checkpoint_state_digest_durable");
    result.checkpoint_core_sequence = parse_u64(values, "checkpoint_core_sequence");
    result.checkpoint_ingress_sequence = parse_u64(values, "checkpoint_ingress_sequence");
    result.checkpoint_canonical = hex_decode(parse_text(values, "checkpoint_canonical_hex"));
    result.final_canonical = hex_decode(parse_text(values, "final_canonical_hex"));
    result.final_event_seq = parse_u64(values, "final_event_seq");
    result.final_core_sequence = parse_u64(values, "final_core_sequence");
    result.final_ingress_sequence = parse_u64(values, "final_ingress_sequence");
    result.error = parse_text(values, "error");
    return result;
}

// Recovery-side structured output. Canonical text is carried as hex so the
// controller can compare it byte-for-byte. This is a read-only observation.
struct RecoveryOutput {
    int scan_status{};
    int scan_tail{};
    bool scan_header_ok{};
    std::uint64_t scan_complete_bytes{};
    std::uint64_t scan_scanned_bytes{};
    std::uint64_t scan_verified_sequence{};
    std::uint64_t scan_verified_batches{};
    bool scan_first_failure_present{};
    int scan_first_failure_format{};
    std::uint64_t scan_first_failure_offset{};
    std::uint32_t scan_first_failure_os{};

    int status{};
    int failure{};
    bool diagnostic_only{};
    bool external_effects{};
    bool certificate_generated{};
    bool dispatch_gate_touched{};

    bool marker_present{};
    std::uint64_t marker_run_id{};
    std::uint64_t marker_initial_event_seq{};
    bool marker_config_crc_ok{};
    bool marker_config_digest_ok{};
    bool marker_initial_crc_ok{};
    bool marker_config_constructs_core{};
    std::uint64_t marker_recovery_epoch{};
    std::uint64_t marker_loss_generation{};
    std::uint64_t marker_latch_version{};

    std::uint64_t first_event_seq{};
    std::uint64_t last_verified_event_seq{};
    std::uint64_t last_applied_event_seq{};
    std::uint64_t input_records{};
    std::uint64_t decision_records{};
    std::uint64_t digest_records{};
    std::uint64_t applied_steps{};
    std::uint64_t decision_verified{};
    std::uint64_t digest_verified{};
    bool decisions_complete{};
    bool digest_coverage_complete{};
    bool unverified_range_present{};
    std::uint64_t unverified_first{};
    std::uint64_t unverified_last{};

    int replay_tail_scan_status{};
    int replay_tail_scan_tail{};
    std::uint64_t replay_tail_complete_bytes{};
    std::uint64_t replay_tail_scanned_bytes{};
    std::uint64_t replay_tail_verified_sequence{};
    bool replay_tail_may_contain_decision{};
    bool replay_tail_first_failure_present{};
    int replay_tail_first_failure_format{};
    std::uint64_t replay_tail_first_failure_offset{};
    std::uint32_t replay_tail_first_failure_os{};

    bool input_only_tail{};
    bool input_only_applied{};
    bool decision_missing{};
    bool step_outcome_recorded{};
    bool input_may_be_unstepped_or_stepped{};
    bool tail_incomplete{};
    bool digest_absent{};
    bool digest_coverage_gap{};
    bool reservation_id_unverified{};
    bool durable_ack_not_reconstructible{};
    bool external_truth_unverified{};
    bool marker_external_latch_state_present{};
    bool needs_external_reconciliation{};

    std::uint64_t final_canonical_size{};
    std::uint32_t final_canonical_crc32{};

    bool state_present{};
    std::uint64_t last_event_seq{};
    std::uint64_t last_core_sequence{};
    std::uint64_t last_ingress_sequence{};
    std::uint64_t last_logical_time{};

    std::uint64_t diagnostic_count{};
    std::uint64_t diagnostic_total{};
    int diagnostic_failure{};
    std::uint64_t diagnostic_event_seq{};
    std::uint64_t diagnostic_journal_batch{};
    std::uint64_t diagnostic_journal_record_seq{};
    std::string diagnostic_field;
    std::string diagnostic_recorded;
    std::string diagnostic_replayed;

    std::string canonical;
};

inline std::string serialize_recovery(const RecoveryOutput& value) {
    std::string output;
    const auto line = [&output](const std::string& key, const std::string& text) {
        output += key;
        output += '=';
        output += text;
        output += '\n';
    };
    const auto flag = [&line](const std::string& key, bool item) {
        line(key, bool_text(item));
    };
    const auto number = [&line](const std::string& key, std::uint64_t item) {
        line(key, std::to_string(item));
    };
    line("recovery_version", "1");
    number("scan_status", static_cast<std::uint64_t>(value.scan_status));
    number("scan_tail", static_cast<std::uint64_t>(value.scan_tail));
    flag("scan_header_ok", value.scan_header_ok);
    number("scan_complete_bytes", value.scan_complete_bytes);
    number("scan_scanned_bytes", value.scan_scanned_bytes);
    number("scan_verified_sequence", value.scan_verified_sequence);
    number("scan_verified_batches", value.scan_verified_batches);
    flag("scan_first_failure_present", value.scan_first_failure_present);
    number("scan_first_failure_format", static_cast<std::uint64_t>(value.scan_first_failure_format));
    number("scan_first_failure_offset", value.scan_first_failure_offset);
    number("scan_first_failure_os", value.scan_first_failure_os);

    number("status", static_cast<std::uint64_t>(value.status));
    number("failure", static_cast<std::uint64_t>(value.failure));
    flag("diagnostic_only", value.diagnostic_only);
    flag("external_effects", value.external_effects);
    flag("certificate_generated", value.certificate_generated);
    flag("dispatch_gate_touched", value.dispatch_gate_touched);

    flag("marker_present", value.marker_present);
    number("marker_run_id", value.marker_run_id);
    number("marker_initial_event_seq", value.marker_initial_event_seq);
    flag("marker_config_crc_ok", value.marker_config_crc_ok);
    flag("marker_config_digest_ok", value.marker_config_digest_ok);
    flag("marker_initial_crc_ok", value.marker_initial_crc_ok);
    flag("marker_config_constructs_core", value.marker_config_constructs_core);
    number("marker_recovery_epoch", value.marker_recovery_epoch);
    number("marker_loss_generation", value.marker_loss_generation);
    number("marker_latch_version", value.marker_latch_version);

    number("first_event_seq", value.first_event_seq);
    number("last_verified_event_seq", value.last_verified_event_seq);
    number("last_applied_event_seq", value.last_applied_event_seq);
    number("input_records", value.input_records);
    number("decision_records", value.decision_records);
    number("digest_records", value.digest_records);
    number("applied_steps", value.applied_steps);
    number("decision_verified", value.decision_verified);
    number("digest_verified", value.digest_verified);
    flag("decisions_complete", value.decisions_complete);
    flag("digest_coverage_complete", value.digest_coverage_complete);
    flag("unverified_range_present", value.unverified_range_present);
    number("unverified_first", value.unverified_first);
    number("unverified_last", value.unverified_last);

    number("replay_tail_scan_status", static_cast<std::uint64_t>(value.replay_tail_scan_status));
    number("replay_tail_scan_tail", static_cast<std::uint64_t>(value.replay_tail_scan_tail));
    number("replay_tail_complete_bytes", value.replay_tail_complete_bytes);
    number("replay_tail_scanned_bytes", value.replay_tail_scanned_bytes);
    number("replay_tail_verified_sequence", value.replay_tail_verified_sequence);
    flag("replay_tail_may_contain_decision", value.replay_tail_may_contain_decision);
    flag("replay_tail_first_failure_present", value.replay_tail_first_failure_present);
    number("replay_tail_first_failure_format", static_cast<std::uint64_t>(value.replay_tail_first_failure_format));
    number("replay_tail_first_failure_offset", value.replay_tail_first_failure_offset);
    number("replay_tail_first_failure_os", value.replay_tail_first_failure_os);

    flag("input_only_tail", value.input_only_tail);
    flag("input_only_applied", value.input_only_applied);
    flag("decision_missing", value.decision_missing);
    flag("step_outcome_recorded", value.step_outcome_recorded);
    flag("input_may_be_unstepped_or_stepped", value.input_may_be_unstepped_or_stepped);
    flag("tail_incomplete", value.tail_incomplete);
    flag("digest_absent", value.digest_absent);
    flag("digest_coverage_gap", value.digest_coverage_gap);
    flag("reservation_id_unverified", value.reservation_id_unverified);
    flag("durable_ack_not_reconstructible", value.durable_ack_not_reconstructible);
    flag("external_truth_unverified", value.external_truth_unverified);
    flag("marker_external_latch_state_present", value.marker_external_latch_state_present);
    flag("needs_external_reconciliation", value.needs_external_reconciliation);

    number("final_canonical_size", value.final_canonical_size);
    number("final_canonical_crc32", value.final_canonical_crc32);
    flag("state_present", value.state_present);
    number("last_event_seq", value.last_event_seq);
    number("last_core_sequence", value.last_core_sequence);
    number("last_ingress_sequence", value.last_ingress_sequence);
    number("last_logical_time", value.last_logical_time);

    number("diagnostic_count", value.diagnostic_count);
    number("diagnostic_total", value.diagnostic_total);
    number("diagnostic_failure", static_cast<std::uint64_t>(value.diagnostic_failure));
    number("diagnostic_event_seq", value.diagnostic_event_seq);
    number("diagnostic_journal_batch", value.diagnostic_journal_batch);
    number("diagnostic_journal_record_seq", value.diagnostic_journal_record_seq);
    line("diagnostic_field", value.diagnostic_field);
    line("diagnostic_recorded", value.diagnostic_recorded);
    line("diagnostic_replayed", value.diagnostic_replayed);
    line("canonical_hex", hex_encode(value.canonical));
    return output;
}

inline RecoveryOutput parse_recovery(const std::string& text) {
    const auto values = parse_lines(text);
    RecoveryOutput result;
    result.scan_status = parse_int(values, "scan_status");
    result.scan_tail = parse_int(values, "scan_tail");
    result.scan_header_ok = parse_flag(values, "scan_header_ok");
    result.scan_complete_bytes = parse_u64(values, "scan_complete_bytes");
    result.scan_scanned_bytes = parse_u64(values, "scan_scanned_bytes");
    result.scan_verified_sequence = parse_u64(values, "scan_verified_sequence");
    result.scan_verified_batches = parse_u64(values, "scan_verified_batches");
    result.scan_first_failure_present = parse_flag(values, "scan_first_failure_present");
    result.scan_first_failure_format = parse_int(values, "scan_first_failure_format");
    result.scan_first_failure_offset = parse_u64(values, "scan_first_failure_offset");
    result.scan_first_failure_os = static_cast<std::uint32_t>(
        parse_u64(values, "scan_first_failure_os"));

    result.status = parse_int(values, "status");
    result.failure = parse_int(values, "failure");
    result.diagnostic_only = parse_flag(values, "diagnostic_only");
    result.external_effects = parse_flag(values, "external_effects");
    result.certificate_generated = parse_flag(values, "certificate_generated");
    result.dispatch_gate_touched = parse_flag(values, "dispatch_gate_touched");

    result.marker_present = parse_flag(values, "marker_present");
    result.marker_run_id = parse_u64(values, "marker_run_id");
    result.marker_initial_event_seq = parse_u64(values, "marker_initial_event_seq");
    result.marker_config_crc_ok = parse_flag(values, "marker_config_crc_ok");
    result.marker_config_digest_ok = parse_flag(values, "marker_config_digest_ok");
    result.marker_initial_crc_ok = parse_flag(values, "marker_initial_crc_ok");
    result.marker_config_constructs_core = parse_flag(values, "marker_config_constructs_core");
    result.marker_recovery_epoch = parse_u64(values, "marker_recovery_epoch");
    result.marker_loss_generation = parse_u64(values, "marker_loss_generation");
    result.marker_latch_version = parse_u64(values, "marker_latch_version");

    result.first_event_seq = parse_u64(values, "first_event_seq");
    result.last_verified_event_seq = parse_u64(values, "last_verified_event_seq");
    result.last_applied_event_seq = parse_u64(values, "last_applied_event_seq");
    result.input_records = parse_u64(values, "input_records");
    result.decision_records = parse_u64(values, "decision_records");
    result.digest_records = parse_u64(values, "digest_records");
    result.applied_steps = parse_u64(values, "applied_steps");
    result.decision_verified = parse_u64(values, "decision_verified");
    result.digest_verified = parse_u64(values, "digest_verified");
    result.decisions_complete = parse_flag(values, "decisions_complete");
    result.digest_coverage_complete = parse_flag(values, "digest_coverage_complete");
    result.unverified_range_present = parse_flag(values, "unverified_range_present");
    result.unverified_first = parse_u64(values, "unverified_first");
    result.unverified_last = parse_u64(values, "unverified_last");

    result.replay_tail_scan_status = parse_int(values, "replay_tail_scan_status");
    result.replay_tail_scan_tail = parse_int(values, "replay_tail_scan_tail");
    result.replay_tail_complete_bytes = parse_u64(values, "replay_tail_complete_bytes");
    result.replay_tail_scanned_bytes = parse_u64(values, "replay_tail_scanned_bytes");
    result.replay_tail_verified_sequence = parse_u64(values, "replay_tail_verified_sequence");
    result.replay_tail_may_contain_decision = parse_flag(values, "replay_tail_may_contain_decision");
    result.replay_tail_first_failure_present = parse_flag(values, "replay_tail_first_failure_present");
    result.replay_tail_first_failure_format = parse_int(values, "replay_tail_first_failure_format");
    result.replay_tail_first_failure_offset = parse_u64(values, "replay_tail_first_failure_offset");
    result.replay_tail_first_failure_os = static_cast<std::uint32_t>(
        parse_u64(values, "replay_tail_first_failure_os"));

    result.input_only_tail = parse_flag(values, "input_only_tail");
    result.input_only_applied = parse_flag(values, "input_only_applied");
    result.decision_missing = parse_flag(values, "decision_missing");
    result.step_outcome_recorded = parse_flag(values, "step_outcome_recorded");
    result.input_may_be_unstepped_or_stepped =
        parse_flag(values, "input_may_be_unstepped_or_stepped");
    result.tail_incomplete = parse_flag(values, "tail_incomplete");
    result.digest_absent = parse_flag(values, "digest_absent");
    result.digest_coverage_gap = parse_flag(values, "digest_coverage_gap");
    result.reservation_id_unverified = parse_flag(values, "reservation_id_unverified");
    result.durable_ack_not_reconstructible = parse_flag(values, "durable_ack_not_reconstructible");
    result.external_truth_unverified = parse_flag(values, "external_truth_unverified");
    result.marker_external_latch_state_present =
        parse_flag(values, "marker_external_latch_state_present");
    result.needs_external_reconciliation = parse_flag(values, "needs_external_reconciliation");

    result.final_canonical_size = parse_u64(values, "final_canonical_size");
    result.final_canonical_crc32 = static_cast<std::uint32_t>(
        parse_u64(values, "final_canonical_crc32"));
    result.state_present = parse_flag(values, "state_present");
    result.last_event_seq = parse_u64(values, "last_event_seq");
    result.last_core_sequence = parse_u64(values, "last_core_sequence");
    result.last_ingress_sequence = parse_u64(values, "last_ingress_sequence");
    result.last_logical_time = parse_u64(values, "last_logical_time");

    result.diagnostic_count = parse_u64(values, "diagnostic_count");
    result.diagnostic_total = parse_u64(values, "diagnostic_total");
    result.diagnostic_failure = parse_int(values, "diagnostic_failure");
    result.diagnostic_event_seq = parse_u64(values, "diagnostic_event_seq");
    result.diagnostic_journal_batch = parse_u64(values, "diagnostic_journal_batch");
    result.diagnostic_journal_record_seq = parse_u64(values, "diagnostic_journal_record_seq");
    result.diagnostic_field = parse_text(values, "diagnostic_field");
    result.diagnostic_recorded = parse_text(values, "diagnostic_recorded");
    result.diagnostic_replayed = parse_text(values, "diagnostic_replayed");
    result.canonical = hex_decode(parse_text(values, "canonical_hex"));
    return result;
}

} // namespace r2b4b
