// R2-B4B recovery child. It runs in a fresh process, opens the original journal
// read-only with the R1 scanner and the sealed B3B file replay, and writes a
// structured observation. It never reads the producer sidecar and never writes,
// repairs or truncates the journal.
#include "r2b4b_common.hpp"
#include "p03/core_replay.hpp"
#include "p03/journal_scan.hpp"
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

namespace {

std::string narrow_ascii(const std::wstring& value) {
    std::string output;
    output.reserve(value.size());
    for (const wchar_t ch : value) {
        if (ch > 127) return {};
        output.push_back(static_cast<char>(ch));
    }
    return output;
}

std::wstring argument(int argc, wchar_t** argv, const std::wstring& name) {
    for (int index = 1; index + 1 < argc; index += 2) {
        if (name == argv[index]) return argv[index + 1];
    }
    return {};
}

void write_text(const std::filesystem::path& path, const std::string& text) {
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    out.write(text.data(), static_cast<std::streamsize>(text.size()));
    out.flush();
    out.close();
}

std::uint64_t parse_number(const std::wstring& text) {
    if (text.empty()) return 0;
    try {
        return std::stoull(text);
    } catch (...) {
        return 0;
    }
}

} // namespace

int wmain(int argc, wchar_t** argv) {
    const auto journal_text = argument(argc, argv, L"--journal");
    const auto out_text = argument(argc, argv, L"--out");
    if (journal_text.empty() || out_text.empty()) return 2;
    const std::filesystem::path journal_path(journal_text);
    const std::filesystem::path out_path(out_text);

    const auto mode_text = narrow_ascii(argument(argc, argv, L"--mode"));
    const auto digest_text = narrow_ascii(argument(argc, argv, L"--digest"));
    const auto config_pin_text = narrow_ascii(argument(argc, argv, L"--config-pin"));
    const auto identity_journal = narrow_ascii(argument(argc, argv, L"--identity-journal"));
    const auto identity_epoch = parse_number(argument(argc, argv, L"--identity-epoch"));
    const auto run_id_text = argument(argc, argv, L"--run-id");
    const auto scan_max = parse_number(argument(argc, argv, L"--scan-max-bytes"));

    p03::ReplayOptions options;
    options.mode = mode_text == "reconstruct" ? p03::ReplayMode::InternalStateReconstruction
                                              : p03::ReplayMode::EvidenceStrict;
    options.digest_policy = digest_text == "require"
        ? p03::DigestPolicy::RequireForEveryEvent
        : p03::DigestPolicy::VerifyWhenPresent;
    if (!identity_journal.empty()) {
        options.expected_identity = p03::JournalIdentity{
            p03::JournalId{identity_journal}, p03::WriterEpoch{identity_epoch}};
    }
    if (!run_id_text.empty()) {
        options.expected_run_id = parse_number(run_id_text);
    }
    if (config_pin_text == "match") {
        options.expected_config = r2b4b::config();
    } else if (config_pin_text == "mismatch") {
        options.expected_config = r2b4b::alternate_config();
    }
    if (scan_max != 0) {
        options.scan_limits.max_file_bytes = static_cast<std::size_t>(scan_max);
    }

    const auto scan = p03::journal_scan_file(journal_path, options.scan_limits);
    auto replay = p03::replay_journal_file(journal_path, options);

    r2b4b::RecoveryOutput output;
    output.scan_status = static_cast<int>(scan.status);
    output.scan_tail = static_cast<int>(scan.tail);
    output.scan_header_ok = scan.header_ok;
    output.scan_complete_bytes = static_cast<std::uint64_t>(scan.complete_bytes);
    output.scan_scanned_bytes = static_cast<std::uint64_t>(scan.scanned_bytes);
    output.scan_verified_sequence = scan.verified_sequence;
    output.scan_verified_batches = static_cast<std::uint64_t>(scan.verified_batches);
    output.scan_first_failure_present = scan.first_failure.has_value();
    if (scan.first_failure) {
        output.scan_first_failure_format = static_cast<int>(scan.first_failure->format_error);
        output.scan_first_failure_offset =
            static_cast<std::uint64_t>(scan.first_failure->offset);
        output.scan_first_failure_os = scan.first_failure->os_error;
    }

    output.status = static_cast<int>(replay.status);
    output.failure = static_cast<int>(replay.failure);
    output.diagnostic_only = replay.diagnostic_only;
    output.external_effects = replay.external_effects;
    output.certificate_generated = replay.certificate_generated;
    output.dispatch_gate_touched = replay.dispatch_gate_touched;

    output.marker_present = replay.marker.present;
    output.marker_run_id = replay.marker.run_id;
    output.marker_initial_event_seq = replay.marker.initial_event_seq;
    output.marker_config_crc_ok = replay.marker.config_crc_ok;
    output.marker_config_digest_ok = replay.marker.config_digest_ok;
    output.marker_initial_crc_ok = replay.marker.initial_crc_ok;
    output.marker_config_constructs_core = replay.marker.config_constructs_core;
    output.marker_recovery_epoch = replay.marker.recovery_epoch;
    output.marker_loss_generation = replay.marker.loss_generation;
    output.marker_latch_version = replay.marker.latch_version;

    output.first_event_seq = replay.coverage.first_event_seq;
    output.last_verified_event_seq = replay.coverage.last_verified_event_seq;
    output.last_applied_event_seq = replay.coverage.last_applied_event_seq;
    output.input_records = replay.coverage.input_records;
    output.decision_records = replay.coverage.decision_records;
    output.digest_records = replay.coverage.digest_records;
    output.applied_steps = replay.coverage.applied_steps;
    output.decision_verified = replay.coverage.decision_verified;
    output.digest_verified = replay.coverage.digest_verified;
    output.decisions_complete = replay.coverage.decisions_complete;
    output.digest_coverage_complete = replay.coverage.digest_coverage_complete;
    output.unverified_range_present = replay.coverage.unverified_event_range.has_value();
    if (replay.coverage.unverified_event_range) {
        output.unverified_first = replay.coverage.unverified_event_range->first;
        output.unverified_last = replay.coverage.unverified_event_range->second;
    }

    output.replay_tail_scan_status = static_cast<int>(replay.tail.scan_status);
    output.replay_tail_scan_tail = static_cast<int>(replay.tail.scan_tail);
    output.replay_tail_complete_bytes =
        static_cast<std::uint64_t>(replay.tail.complete_bytes);
    output.replay_tail_scanned_bytes =
        static_cast<std::uint64_t>(replay.tail.scanned_bytes);
    output.replay_tail_verified_sequence = replay.tail.verified_sequence;
    output.replay_tail_may_contain_decision = replay.tail.tail_may_contain_decision;
    output.replay_tail_first_failure_present = replay.tail.first_failure.has_value();
    if (replay.tail.first_failure) {
        output.replay_tail_first_failure_format =
            static_cast<int>(replay.tail.first_failure->format_error);
        output.replay_tail_first_failure_offset =
            static_cast<std::uint64_t>(replay.tail.first_failure->offset);
        output.replay_tail_first_failure_os = replay.tail.first_failure->os_error;
    }

    output.input_only_tail = replay.uncertainty.input_only_tail;
    output.input_only_applied = replay.uncertainty.input_only_applied;
    output.decision_missing = replay.uncertainty.decision_missing;
    output.step_outcome_recorded = replay.uncertainty.step_outcome_recorded;
    output.input_may_be_unstepped_or_stepped =
        replay.uncertainty.input_may_be_unstepped_or_stepped;
    output.tail_incomplete = replay.uncertainty.tail_incomplete;
    output.digest_absent = replay.uncertainty.digest_absent;
    output.digest_coverage_gap = replay.uncertainty.digest_coverage_gap;
    output.reservation_id_unverified = replay.uncertainty.reservation_id_unverified;
    output.durable_ack_not_reconstructible =
        replay.uncertainty.durable_ack_not_reconstructible;
    output.external_truth_unverified = replay.uncertainty.external_truth_unverified;
    output.marker_external_latch_state_present =
        replay.uncertainty.marker_external_latch_state_present;
    output.needs_external_reconciliation =
        replay.uncertainty.needs_external_reconciliation;

    output.final_canonical_size = replay.final_canonical_size;
    output.final_canonical_crc32 = replay.final_canonical_crc32;
    output.state_present = replay.state_view != nullptr;
    if (replay.state_view) {
        output.last_event_seq = replay.state_view->last_event_seq();
        output.last_core_sequence = replay.state_view->last_core_sequence();
        output.last_ingress_sequence = replay.state_view->last_ingress_sequence();
        output.last_logical_time =
            static_cast<std::uint64_t>(replay.state_view->last_logical_time());
        output.canonical = std::string(replay.state_view->canonical_state());
    }

    output.diagnostic_count = static_cast<std::uint64_t>(replay.diagnostic_count);
    output.diagnostic_total = static_cast<std::uint64_t>(replay.diagnostic_total);
    if (replay.diagnostic_count != 0) {
        const auto& diagnostic = replay.diagnostics[0];
        output.diagnostic_failure = static_cast<int>(diagnostic.failure);
        output.diagnostic_event_seq = diagnostic.event_seq;
        output.diagnostic_journal_batch = diagnostic.journal_batch;
        output.diagnostic_journal_record_seq = diagnostic.journal_record_seq;
        output.diagnostic_field = diagnostic.field;
        output.diagnostic_recorded = diagnostic.recorded;
        output.diagnostic_replayed = diagnostic.replayed;
    }

    write_text(out_path, r2b4b::serialize_recovery(output));
    return 0;
}
