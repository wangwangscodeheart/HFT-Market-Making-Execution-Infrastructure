// R2-B4B test controller. Each case starts a real producer child (production
// Coordinator + Worker + File), terminates it at a deterministic checkpoint or
// lets it shut down, then starts a fresh recovery child that reads only the
// journal and emits a structured ReplayResult. Sidecars are read only by the
// controller for test expectations; the recovery child never sees them.
#include "test.hpp"
#include "r2b4b_common.hpp"
#include "p03/business_journal_codec.hpp"
#include "p03/core.hpp"
#include "p03/core_replay.hpp"
#include "p03/journal_format.hpp"
#include "p03/journal_scan.hpp"
#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iostream>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <bcrypt.h>

using namespace p03;

namespace {

constexpr DWORD kCrashExitCode = 0xC3E0;

std::filesystem::path executable_directory() {
    static const std::filesystem::path directory = [] {
        std::wstring buffer(32768, L'\0');
        const DWORD length = GetModuleFileNameW(nullptr, buffer.data(),
                                                static_cast<DWORD>(buffer.size()));
        if (length == 0 || length >= buffer.size()) return std::filesystem::path{};
        buffer.resize(length);
        return std::filesystem::path(buffer).parent_path();
    }();
    return directory;
}

std::wstring quote_path(const std::filesystem::path& path) {
    const std::wstring value = path.wstring();
    std::wstring quoted = L"\"";
    for (const wchar_t ch : value) {
        if (ch == L'"') quoted += L'\\';
        quoted += ch;
    }
    quoted += L"\"";
    return quoted;
}

std::wstring quote_ascii(const std::string& value) {
    std::wstring quoted = L"\"";
    for (const unsigned char ch : value) quoted += static_cast<wchar_t>(ch);
    quoted += L"\"";
    return quoted;
}

std::string read_text(const std::filesystem::path& path) {
    std::ifstream input(path, std::ios::binary);
    if (!input) return {};
    std::string text;
    input.seekg(0, std::ios::end);
    const auto size = input.tellg();
    if (size > 0) {
        text.resize(static_cast<std::size_t>(size));
        input.seekg(0);
        input.read(text.data(), static_cast<std::streamsize>(text.size()));
    }
    return text;
}

std::vector<std::byte> read_bytes(const std::filesystem::path& path) {
    std::ifstream input(path, std::ios::binary | std::ios::ate);
    if (!input) return {};
    const auto end = input.tellg();
    if (end < 0) return {};
    std::vector<std::byte> bytes(static_cast<std::size_t>(end));
    input.seekg(0);
    input.read(reinterpret_cast<char*>(bytes.data()),
               static_cast<std::streamsize>(bytes.size()));
    return bytes;
}

void write_bytes(const std::filesystem::path& path, const std::vector<std::byte>& bytes) {
    std::ofstream output(path, std::ios::binary | std::ios::trunc);
    output.write(reinterpret_cast<const char*>(bytes.data()),
                 static_cast<std::streamsize>(bytes.size()));
    output.flush();
}

std::string sha256_hex(const std::filesystem::path& path) {
    const auto bytes = read_bytes(path);
    BCRYPT_ALG_HANDLE algorithm{};
    BCRYPT_HASH_HANDLE hash{};
    std::array<unsigned char, 32> digest{};
    NTSTATUS status = BCryptOpenAlgorithmProvider(&algorithm, BCRYPT_SHA256_ALGORITHM,
                                                  nullptr, 0);
    if (status < 0) throw std::runtime_error("BCryptOpenAlgorithmProvider failed");
    status = BCryptCreateHash(algorithm, &hash, nullptr, 0, nullptr, 0, 0);
    if (status < 0) {
        BCryptCloseAlgorithmProvider(algorithm, 0);
        throw std::runtime_error("BCryptCreateHash failed");
    }
    status = BCryptHashData(hash, reinterpret_cast<PUCHAR>(const_cast<std::byte*>(bytes.data())),
                            static_cast<ULONG>(bytes.size()), 0);
    if (status >= 0) {
        status = BCryptFinishHash(hash, digest.data(), static_cast<ULONG>(digest.size()), 0);
    }
    BCryptDestroyHash(hash);
    BCryptCloseAlgorithmProvider(algorithm, 0);
    if (status < 0) throw std::runtime_error("BCrypt hashing failed");
    static constexpr char digits[] = "0123456789abcdef";
    std::string output;
    output.reserve(digest.size() * 2U);
    for (const unsigned char byte : digest) {
        output.push_back(digits[(byte >> 4U) & 0x0FU]);
        output.push_back(digits[byte & 0x0FU]);
    }
    return output;
}

std::vector<std::string> directory_entries(const std::filesystem::path& directory) {
    std::vector<std::string> entries;
    std::error_code error;
    for (const auto& entry : std::filesystem::directory_iterator(directory, error)) {
        if (error) break;
        entries.push_back(entry.path().filename().string());
    }
    std::sort(entries.begin(), entries.end());
    return entries;
}

struct TempDir {
    std::filesystem::path root;
    std::filesystem::path journal_dir;
    std::filesystem::path obs_dir;
    std::size_t recovery_serial{};
    TempDir() {
        static std::size_t serial{};
        const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
        root = std::filesystem::temp_directory_path() /
            ("p03_r2b4b_" + std::to_string(stamp) + "_" + std::to_string(++serial));
        journal_dir = root / "journal";
        obs_dir = root / "obs";
        std::filesystem::create_directories(journal_dir);
        std::filesystem::create_directories(obs_dir);
    }
    ~TempDir() {
        std::error_code error;
        if (std::uncaught_exceptions() == 0) {
            std::filesystem::remove_all(root, error);
        } else {
            std::cerr << "R2B4B evidence retained: " << root.string() << '\n';
        }
    }
    [[nodiscard]] std::filesystem::path journal_path() const { return journal_dir / "case.journal"; }
    [[nodiscard]] std::filesystem::path phase_path() const { return obs_dir / "producer.phase"; }
    [[nodiscard]] std::filesystem::path sidecar_path() const { return obs_dir / "producer.sidecar"; }
    [[nodiscard]] std::filesystem::path recovery_output(const std::string& tag) {
        return obs_dir / (tag + "_" + std::to_string(++recovery_serial) + ".result");
    }
};

struct ChildProcess {
    PROCESS_INFORMATION info{};
    bool active{};
    DWORD exit_code{};
    ~ChildProcess() { terminate(); }
    bool start(const std::filesystem::path& executable, const std::wstring& command) {
        STARTUPINFOW startup{};
        startup.cb = sizeof(startup);
        std::wstring mutable_command = command;
        if (!CreateProcessW(executable.c_str(), mutable_command.data(), nullptr, nullptr,
                            FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &startup, &info)) {
            return false;
        }
        active = true;
        return true;
    }
    bool wait_for_phase(const std::filesystem::path& phase, const std::string& expected,
                        DWORD timeout_ms, std::string& last_content) {
        const auto deadline = std::chrono::steady_clock::now() +
            std::chrono::milliseconds(timeout_ms);
        while (std::chrono::steady_clock::now() < deadline) {
            if (WaitForSingleObject(info.hProcess, 0) == WAIT_OBJECT_0) return false;
            last_content = read_text(phase);
            while (!last_content.empty() &&
                   (last_content.back() == '\n' || last_content.back() == '\r')) {
                last_content.pop_back();
            }
            if (last_content == expected) return true;
            if (last_content.rfind("fatal", 0) == 0) return false;
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        return false;
    }
    bool wait_exit(DWORD timeout_ms) {
        if (!active) return true;
        return WaitForSingleObject(info.hProcess, timeout_ms) == WAIT_OBJECT_0;
    }
    void terminate() {
        if (!active) return;
        if (WaitForSingleObject(info.hProcess, 0) != WAIT_OBJECT_0) {
            TerminateProcess(info.hProcess, kCrashExitCode);
        }
        WaitForSingleObject(info.hProcess, 5000);
        GetExitCodeProcess(info.hProcess, &exit_code);
        CloseHandle(info.hThread);
        CloseHandle(info.hProcess);
        active = false;
    }
};

std::string crash_token(const std::string& scenario) {
    if (scenario == "marker_durable") return "marker_durable_acked";
    if (scenario == "input_durable_before_ack") return "input_durable_before_ack";
    if (scenario == "input_acked_before_step") return "input_acked_before_step";
    if (scenario == "step_before_decision") return "step_applied_before_decision";
    if (scenario == "decision_durable") return "decision_durable_acked";
    if (scenario == "digest_durable") return "digest_durable_acked";
    if (scenario == "input_partial") return "input_partial_write";
    if (scenario == "digest_partial") return "digest_partial_write";
    if (scenario == "marker_partial") return "marker_partial_write";
    return {};
}

struct ProducerRun {
    r2b4b::Sidecar sidecar;
    std::filesystem::path journal;
    DWORD exit_code{};
};

std::string diagnostics_for(const TempDir& temp) {
    return "phase=" + read_text(temp.phase_path()) +
        " sidecar=" + read_text(temp.sidecar_path());
}

ProducerRun run_producer(TempDir& temp, const std::string& scenario, bool expect_crash) {
    const auto child = executable_directory() / L"p03_r2b4b_producer.exe";
    if (!std::filesystem::exists(child)) {
        throw std::runtime_error("missing producer executable: " + child.string());
    }
    const auto journal = temp.journal_path();
    const std::wstring command = quote_path(child) +
        L" --journal " + quote_path(journal) +
        L" --scenario " + quote_ascii(scenario) +
        L" --phase " + quote_path(temp.phase_path()) +
        L" --sidecar " + quote_path(temp.sidecar_path());
    ChildProcess process;
    if (!process.start(child, command)) {
        throw std::runtime_error("CreateProcessW failed for producer");
    }
    if (expect_crash) {
        const auto token = crash_token(scenario);
        if (token.empty()) throw std::runtime_error("unknown crash scenario " + scenario);
        std::string last;
        if (!process.wait_for_phase(temp.phase_path(), token, 15000, last)) {
            process.terminate();
            throw std::runtime_error("producer checkpoint not reached: " + scenario +
                                     " last_phase=" + last + " " + diagnostics_for(temp));
        }
        process.terminate();
        if (process.exit_code != kCrashExitCode) {
            throw std::runtime_error("producer exit code mismatch: " + scenario +
                                     " exit=" + std::to_string(process.exit_code));
        }
    } else {
        if (!process.wait_exit(30000)) {
            process.terminate();
            throw std::runtime_error("producer did not exit: " + scenario + " " +
                                     diagnostics_for(temp));
        }
        process.terminate();
        if (process.exit_code != 0) {
            throw std::runtime_error("producer failed: " + scenario +
                                     " exit=" + std::to_string(process.exit_code) + " " +
                                     diagnostics_for(temp));
        }
    }
    ProducerRun run;
    run.journal = journal;
    run.exit_code = process.exit_code;
    const auto sidecar_text = read_text(temp.sidecar_path());
    if (sidecar_text.empty()) {
        throw std::runtime_error("producer sidecar missing: " + temp.sidecar_path().string());
    }
    run.sidecar = r2b4b::parse_sidecar(sidecar_text);
    return run;
}

struct RecoveryRequest {
    std::string mode{"strict"};
    std::string digest{"verify"};
    bool pin_identity{true};
    std::string identity_journal{r2b4b::expected_identity().journal.value};
    std::uint64_t identity_epoch{1};
    bool pin_run_id{true};
    std::uint64_t run_id{r2b4b::fixture_run_id};
    std::string config_pin{"match"};
    std::string tag{"recovery"};
};

r2b4b::RecoveryOutput run_recovery(TempDir& temp, const std::filesystem::path& journal,
                                   const RecoveryRequest& request) {
    const auto child = executable_directory() / L"p03_r2b4b_recovery.exe";
    if (!std::filesystem::exists(child)) {
        throw std::runtime_error("missing recovery executable: " + child.string());
    }
    const auto output_path = temp.recovery_output(request.tag);
    std::wstring command = quote_path(child) +
        L" --journal " + quote_path(journal) +
        L" --out " + quote_path(output_path) +
        L" --mode " + quote_ascii(request.mode) +
        L" --digest " + quote_ascii(request.digest) +
        L" --config-pin " + quote_ascii(request.config_pin) +
        L" --scan-max-bytes 8388608";
    if (request.pin_identity) {
        command += L" --identity-journal " + quote_ascii(request.identity_journal) +
            L" --identity-epoch " + std::to_wstring(request.identity_epoch);
    }
    if (request.pin_run_id) {
        command += L" --run-id " + std::to_wstring(request.run_id);
    }
    ChildProcess process;
    if (!process.start(child, command)) {
        throw std::runtime_error("CreateProcessW failed for recovery");
    }
    if (!process.wait_exit(30000)) {
        process.terminate();
        throw std::runtime_error("recovery did not exit: " + output_path.string());
    }
    process.terminate();
    if (process.exit_code != 0) {
        throw std::runtime_error("recovery failed: exit=" +
                                 std::to_string(process.exit_code) + " out=" +
                                 output_path.string());
    }
    const auto text = read_text(output_path);
    if (text.empty()) {
        throw std::runtime_error("recovery output missing: " + output_path.string());
    }
    return r2b4b::parse_recovery(text);
}

struct ExpectedState {
    std::string canonical;
    std::uint64_t last_core_sequence{};
    std::uint64_t last_ingress_sequence{};
    LogicalTime last_logical_time{};
};

ExpectedState expected_state(const std::vector<BusinessEvent>& events,
                             const std::vector<LogicalTime>& times,
                             std::size_t count) {
    CoreLoop core(r2b4b::config());
    StepResult last;
    LogicalTime last_time{};
    for (std::size_t index = 0; index < count; ++index) {
        last = core.step(events[index], times[index]);
        last_time = times[index];
    }
    ExpectedState state;
    state.canonical = core.canonical_state();
    state.last_core_sequence = last.core_sequence;
    state.last_ingress_sequence = last.ingress_sequence;
    state.last_logical_time = last_time;
    return state;
}

std::uint32_t canonical_crc32(const std::string& canonical) {
    return journal_crc32(std::span<const std::byte>(
        reinterpret_cast<const std::byte*>(canonical.data()), canonical.size()));
}

void check_no_external_effects(const r2b4b::RecoveryOutput& result) {
    CHECK(!result.external_effects);
    CHECK(!result.certificate_generated);
    CHECK(!result.dispatch_gate_touched);
}

void check_finalized_uncertainty(const r2b4b::RecoveryOutput& result) {
    CHECK(result.durable_ack_not_reconstructible);
    CHECK(result.external_truth_unverified);
    CHECK(result.needs_external_reconciliation);
}

void verify_marker_only(const r2b4b::RecoveryOutput& result,
                        const ExpectedState& expected) {
    CHECK_EQ(result.status, static_cast<int>(ReplayStatus::MarkerOnly));
    CHECK_EQ(result.failure, static_cast<int>(ReplayFailure::None));
    CHECK(result.state_present);
    CHECK(!result.diagnostic_only);
    CHECK_EQ(result.applied_steps, std::uint64_t{0});
    CHECK_EQ(result.input_records, std::uint64_t{0});
    CHECK_EQ(result.decision_records, std::uint64_t{0});
    CHECK(result.marker_present);
    CHECK(result.marker_config_crc_ok);
    CHECK(result.marker_config_digest_ok);
    CHECK(result.marker_initial_crc_ok);
    CHECK(result.marker_config_constructs_core);
    CHECK_EQ(result.marker_run_id, r2b4b::fixture_run_id);
    CHECK_EQ(result.scan_status, static_cast<int>(JournalScanStatus::Clean));
    CHECK_EQ(result.replay_tail_scan_status, static_cast<int>(JournalScanStatus::Clean));
    CHECK(!result.tail_incomplete);
    CHECK_EQ(result.canonical, expected.canonical);
    CHECK_EQ(result.last_event_seq, std::uint64_t{0});
    CHECK_EQ(result.last_core_sequence, std::uint64_t{0});
    CHECK_EQ(result.last_ingress_sequence, std::uint64_t{0});
    CHECK_EQ(result.final_canonical_size,
             static_cast<std::uint64_t>(expected.canonical.size()));
    CHECK_EQ(result.final_canonical_crc32, canonical_crc32(expected.canonical));
    check_finalized_uncertainty(result);
    check_no_external_effects(result);
}

void verify_complete(const r2b4b::RecoveryOutput& result,
                     const ExpectedState& expected,
                     std::size_t count, bool require_digest) {
    CHECK_EQ(result.status, static_cast<int>(ReplayStatus::Complete));
    CHECK_EQ(result.failure, static_cast<int>(ReplayFailure::None));
    CHECK(result.state_present);
    CHECK(!result.diagnostic_only);
    CHECK_EQ(result.applied_steps, static_cast<std::uint64_t>(count));
    CHECK_EQ(result.decision_verified, static_cast<std::uint64_t>(count));
    CHECK_EQ(result.last_verified_event_seq, static_cast<std::uint64_t>(count));
    CHECK_EQ(result.last_applied_event_seq, static_cast<std::uint64_t>(count));
    CHECK(result.decisions_complete);
    CHECK_EQ(result.scan_status, static_cast<int>(JournalScanStatus::Clean));
    CHECK_EQ(result.replay_tail_scan_status, static_cast<int>(JournalScanStatus::Clean));
    CHECK(!result.tail_incomplete);
    CHECK(!result.input_only_tail);
    CHECK(!result.input_only_applied);
    CHECK(!result.decision_missing);
    if (require_digest) {
        CHECK_EQ(result.digest_records, static_cast<std::uint64_t>(count));
        CHECK_EQ(result.digest_verified, static_cast<std::uint64_t>(count));
        CHECK(result.digest_coverage_complete);
        CHECK(!result.digest_absent);
        CHECK(!result.reservation_id_unverified);
    } else {
        CHECK_EQ(result.digest_records, std::uint64_t{0});
        CHECK_EQ(result.digest_verified, std::uint64_t{0});
        CHECK(!result.digest_coverage_complete);
        CHECK(result.digest_absent);
        CHECK(result.reservation_id_unverified);
    }
    CHECK_EQ(result.canonical, expected.canonical);
    CHECK_EQ(result.last_event_seq, static_cast<std::uint64_t>(count));
    CHECK_EQ(result.last_core_sequence, expected.last_core_sequence);
    CHECK_EQ(result.last_ingress_sequence, expected.last_ingress_sequence);
    CHECK_EQ(result.last_logical_time, expected.last_logical_time);
    CHECK_EQ(result.final_canonical_size,
             static_cast<std::uint64_t>(expected.canonical.size()));
    CHECK_EQ(result.final_canonical_crc32, canonical_crc32(expected.canonical));
    check_finalized_uncertainty(result);
    check_no_external_effects(result);
}

void verify_partial_input_only_strict(const r2b4b::RecoveryOutput& result,
                                      const ExpectedState& expected,
                                      std::uint64_t prefix) {
    CHECK_EQ(result.status, static_cast<int>(ReplayStatus::Partial));
    CHECK_EQ(result.failure, static_cast<int>(ReplayFailure::None));
    CHECK(result.state_present);
    CHECK(!result.diagnostic_only);
    CHECK_EQ(result.input_records, prefix + 1U);
    CHECK_EQ(result.decision_records, prefix);
    CHECK_EQ(result.decision_verified, prefix);
    CHECK_EQ(result.applied_steps, prefix);
    CHECK_EQ(result.last_verified_event_seq, prefix);
    CHECK_EQ(result.last_applied_event_seq, prefix);
    CHECK(!result.decisions_complete);
    CHECK(result.input_only_tail);
    CHECK(result.decision_missing);
    CHECK(!result.input_only_applied);
    CHECK(result.input_may_be_unstepped_or_stepped);
    CHECK(result.step_outcome_recorded);
    CHECK(result.unverified_range_present);
    CHECK_EQ(result.unverified_first, prefix + 1U);
    CHECK_EQ(result.unverified_last, prefix + 1U);
    CHECK(result.digest_absent);
    CHECK(!result.digest_coverage_gap);
    CHECK_EQ(result.scan_status, static_cast<int>(JournalScanStatus::Clean));
    CHECK(!result.tail_incomplete);
    CHECK_EQ(result.canonical, expected.canonical);
    CHECK_EQ(result.last_event_seq, prefix);
    CHECK_EQ(result.last_core_sequence, expected.last_core_sequence);
    CHECK_EQ(result.last_ingress_sequence, expected.last_ingress_sequence);
    CHECK_EQ(result.last_logical_time, expected.last_logical_time);
    check_finalized_uncertainty(result);
    check_no_external_effects(result);
}

void verify_partial_input_only_opt_in(const r2b4b::RecoveryOutput& result,
                                      const ExpectedState& expected,
                                      std::uint64_t prefix) {
    CHECK_EQ(result.status, static_cast<int>(ReplayStatus::Partial));
    CHECK_EQ(result.failure, static_cast<int>(ReplayFailure::None));
    CHECK(result.state_present);
    CHECK_EQ(result.input_records, prefix + 1U);
    CHECK_EQ(result.decision_records, prefix);
    CHECK_EQ(result.decision_verified, prefix);
    CHECK_EQ(result.applied_steps, prefix + 1U);
    CHECK_EQ(result.last_verified_event_seq, prefix);
    CHECK_EQ(result.last_applied_event_seq, prefix + 1U);
    CHECK(!result.decisions_complete);
    CHECK(result.input_only_tail);
    CHECK(result.decision_missing);
    CHECK(result.input_only_applied);
    CHECK(result.input_may_be_unstepped_or_stepped);
    CHECK(!result.step_outcome_recorded);
    CHECK(result.reservation_id_unverified);
    CHECK(result.unverified_range_present);
    CHECK_EQ(result.unverified_first, prefix + 1U);
    CHECK_EQ(result.unverified_last, prefix + 1U);
    CHECK_EQ(result.canonical, expected.canonical);
    CHECK_EQ(result.last_event_seq, prefix + 1U);
    CHECK_EQ(result.last_core_sequence, expected.last_core_sequence);
    CHECK_EQ(result.last_ingress_sequence, expected.last_ingress_sequence);
    CHECK_EQ(result.last_logical_time, expected.last_logical_time);
    check_finalized_uncertainty(result);
    check_no_external_effects(result);
}

void verify_partial_tail_incomplete(const r2b4b::RecoveryOutput& result,
                                    const ExpectedState& expected,
                                    std::uint64_t complete_events) {
    CHECK_EQ(result.status, static_cast<int>(ReplayStatus::Partial));
    CHECK_EQ(result.failure, static_cast<int>(ReplayFailure::None));
    CHECK(result.state_present);
    CHECK(!result.diagnostic_only);
    CHECK_EQ(result.scan_status, static_cast<int>(JournalScanStatus::TailIncomplete));
    CHECK_EQ(result.replay_tail_scan_status,
             static_cast<int>(JournalScanStatus::TailIncomplete));
    CHECK(result.tail_incomplete);
    CHECK(result.replay_tail_may_contain_decision);
    CHECK_EQ(result.input_records, complete_events);
    CHECK_EQ(result.decision_verified, complete_events);
    CHECK_EQ(result.applied_steps, complete_events);
    CHECK_EQ(result.last_verified_event_seq, complete_events);
    CHECK_EQ(result.last_applied_event_seq, complete_events);
    CHECK(result.decisions_complete);
    CHECK(!result.input_only_tail);
    CHECK(!result.decision_missing);
    CHECK(!result.input_only_applied);
    CHECK_EQ(result.canonical, expected.canonical);
    CHECK_EQ(result.last_event_seq, complete_events);
    CHECK_EQ(result.last_core_sequence, expected.last_core_sequence);
    CHECK_EQ(result.last_ingress_sequence, expected.last_ingress_sequence);
    CHECK_EQ(result.last_logical_time, expected.last_logical_time);
    check_finalized_uncertainty(result);
    check_no_external_effects(result);
}

void verify_failed(const r2b4b::RecoveryOutput& result, ReplayFailure failure) {
    CHECK_EQ(result.status, static_cast<int>(ReplayStatus::Failed));
    CHECK_EQ(result.failure, static_cast<int>(failure));
    CHECK(!result.state_present);
    CHECK(result.diagnostic_only);
    CHECK_EQ(result.canonical, std::string{});
    check_no_external_effects(result);
}

void check_journal_read_only(const std::filesystem::path& journal,
                             const std::string& before_sha,
                             const std::vector<std::string>& before_entries,
                             const std::filesystem::path& journal_dir) {
    CHECK_EQ(sha256_hex(journal), before_sha);
    CHECK(directory_entries(journal_dir) == before_entries);
}

struct DecodedBatch {
    std::size_t offset{};
    std::size_t consumed{};
    JournalBatch batch;
    JournalBatchBoundary boundary;
};

struct DecodedJournal {
    JournalFileHeader header;
    std::vector<DecodedBatch> batches;
};

DecodedJournal decode_journal(const std::vector<std::byte>& bytes) {
    if (bytes.size() < journal_file_header_size) {
        throw std::runtime_error("journal too short to decode");
    }
    const auto header = decode_journal_file_header(
        std::span<const std::byte>(bytes.data(), journal_file_header_size));
    if (header.error != JournalFormatError::None) {
        throw std::runtime_error("header decode failed");
    }
    DecodedJournal result;
    result.header = header.header;
    std::size_t offset = journal_file_header_size;
    while (offset < bytes.size()) {
        const auto decoded = decode_journal_batch(
            std::span<const std::byte>(bytes.data() + offset, bytes.size() - offset),
            result.header);
        if (decoded.error != JournalFormatError::None || decoded.consumed == 0) {
            throw std::runtime_error("batch decode failed during mutation");
        }
        result.batches.push_back(DecodedBatch{offset, decoded.consumed, decoded.batch,
                                              decoded.boundary});
        offset += decoded.consumed;
    }
    return result;
}

std::optional<std::pair<std::size_t, std::size_t>> find_digest(
    const DecodedJournal& journal, std::uint64_t through_event_seq) {
    for (std::size_t batch_index = 0; batch_index < journal.batches.size(); ++batch_index) {
        const auto& batch = journal.batches[batch_index].batch;
        for (std::size_t record_index = 0; record_index < batch.records.size();
             ++record_index) {
            const auto& record = batch.records[record_index];
            if (record.type != JournalRecordType::StateDigest) continue;
            const auto decoded = decode_business_state_digest(record.payload);
            if (decoded.value && decoded.value->through_event_seq == through_event_seq) {
                return std::make_pair(batch_index, record_index);
            }
        }
    }
    return std::nullopt;
}

std::vector<std::byte> rebuild_with_batch(const std::vector<std::byte>& bytes,
                                          const DecodedJournal& journal,
                                          std::size_t target_index,
                                          const JournalBatch& replacement) {
    const auto encoded = encode_journal_batch(replacement, journal.header);
    if (encoded.error != JournalFormatError::None) {
        throw std::runtime_error("replacement batch encode failed");
    }
    std::vector<std::byte> output(bytes.begin(),
                                  bytes.begin() + static_cast<std::ptrdiff_t>(
                                      journal_file_header_size));
    for (std::size_t index = 0; index < journal.batches.size(); ++index) {
        const auto& span = journal.batches[index];
        if (index == target_index) {
            output.insert(output.end(), encoded.bytes.begin(), encoded.bytes.end());
        } else {
            output.insert(output.end(),
                          bytes.begin() + static_cast<std::ptrdiff_t>(span.offset),
                          bytes.begin() + static_cast<std::ptrdiff_t>(
                              span.offset + span.consumed));
        }
    }
    return output;
}

std::vector<std::byte> mutate_digest(const std::vector<std::byte>& bytes,
                                     std::uint64_t through_event_seq,
                                     const std::function<void(BusinessStateDigest&)>& mutate) {
    const auto journal = decode_journal(bytes);
    const auto location = find_digest(journal, through_event_seq);
    if (!location) throw std::runtime_error("state digest not found for mutation");
    auto batch = journal.batches[location->first].batch;
    auto& record = batch.records[location->second];
    const auto decoded = decode_business_state_digest(record.payload);
    if (!decoded.value) throw std::runtime_error("state digest decode failed");
    BusinessStateDigest digest = *decoded.value;
    mutate(digest);
    const auto encoded = encode_business_state_digest(digest);
    if (encoded.error != BusinessCodecError::None) {
        throw std::runtime_error("state digest re-encode failed");
    }
    record.payload = encoded.bytes;
    return rebuild_with_batch(bytes, journal, location->first, batch);
}

BusinessStateDigest read_digest(const std::vector<std::byte>& bytes,
                                std::uint64_t through_event_seq) {
    const auto journal = decode_journal(bytes);
    const auto location = find_digest(journal, through_event_seq);
    if (!location) throw std::runtime_error("state digest not found");
    const auto decoded = decode_business_state_digest(
        journal.batches[location->first].batch.records[location->second].payload);
    if (!decoded.value) throw std::runtime_error("state digest decode failed");
    return *decoded.value;
}

std::vector<std::byte> corrupt_last_batch_byte(std::vector<std::byte> bytes) {
    if (bytes.empty()) throw std::runtime_error("empty journal for corruption");
    bytes.back() ^= std::byte{0x01};
    return bytes;
}

} // namespace

TEST_CASE(R2B4B_marker_only) {
    TempDir temp;
    const auto producer = run_producer(temp, "marker_only", false);
    const auto before = sha256_hex(producer.journal);
    const auto entries = directory_entries(temp.journal_dir);
    const auto expected = expected_state({}, {}, 0);
    RecoveryRequest request;
    request.tag = "marker_only";
    const auto result = run_recovery(temp, producer.journal, request);
    verify_marker_only(result, expected);
    check_journal_read_only(producer.journal, before, entries, temp.journal_dir);
    CHECK_EQ(producer.sidecar.completed_events, std::uint64_t{0});
    CHECK(producer.sidecar.error.empty());
}

TEST_CASE(R2B4B_marker_durable_crash_equals_marker_only_bytes) {
    TempDir normal_temp;
    const auto normal = run_producer(normal_temp, "marker_only", false);
    TempDir crash_temp;
    const auto crash = run_producer(crash_temp, "marker_durable", true);
    CHECK(read_bytes(normal.journal) == read_bytes(crash.journal));
    const auto before = sha256_hex(crash.journal);
    const auto entries = directory_entries(crash_temp.journal_dir);
    RecoveryRequest request;
    request.tag = "marker_durable";
    const auto result = run_recovery(crash_temp, crash.journal, request);
    verify_marker_only(result, expected_state({}, {}, 0));
    check_journal_read_only(crash.journal, before, entries, crash_temp.journal_dir);
    CHECK(crash.sidecar.checkpoint_present);
    CHECK_EQ(crash.sidecar.checkpoint_stage, std::string{"marker_durable_acked"});
    CHECK(!crash.sidecar.input_durable);
    CHECK(!crash.sidecar.input_acknowledged);
    CHECK(!crash.sidecar.step_applied);
}

TEST_CASE(R2B4B_single_transaction_complete) {
    TempDir temp;
    const auto producer = run_producer(temp, "single", false);
    const auto before = sha256_hex(producer.journal);
    const auto entries = directory_entries(temp.journal_dir);
    const auto events = r2b4b::single_events();
    const auto times = r2b4b::single_times();
    const auto expected = expected_state(events, times, events.size());
    RecoveryRequest request;
    request.tag = "single";
    const auto result = run_recovery(temp, producer.journal, request);
    verify_complete(result, expected, events.size(), false);
    check_journal_read_only(producer.journal, before, entries, temp.journal_dir);
    CHECK_EQ(producer.sidecar.completed_events, std::uint64_t{1});
    CHECK_EQ(producer.sidecar.completed_steps, std::uint64_t{1});
}

TEST_CASE(R2B4B_multi_transaction_complete) {
    TempDir temp;
    const auto producer = run_producer(temp, "multi", false);
    const auto before = sha256_hex(producer.journal);
    const auto entries = directory_entries(temp.journal_dir);
    const auto events = r2b4b::main_events();
    const auto times = r2b4b::main_times();
    const auto expected = expected_state(events, times, events.size());
    RecoveryRequest request;
    request.tag = "multi";
    const auto result = run_recovery(temp, producer.journal, request);
    verify_complete(result, expected, events.size(), false);
    check_journal_read_only(producer.journal, before, entries, temp.journal_dir);
    CHECK_EQ(producer.sidecar.completed_events, std::uint64_t{3});
    CHECK_EQ(producer.sidecar.completed_steps, std::uint64_t{3});
}

TEST_CASE(R2B4B_multi_transaction_with_digest) {
    TempDir temp;
    const auto producer = run_producer(temp, "multi_digest", false);
    const auto before = sha256_hex(producer.journal);
    const auto entries = directory_entries(temp.journal_dir);
    const auto events = r2b4b::main_events();
    const auto times = r2b4b::main_times();
    const auto expected = expected_state(events, times, events.size());
    RecoveryRequest request;
    request.tag = "multi_digest";
    const auto result = run_recovery(temp, producer.journal, request);
    verify_complete(result, expected, events.size(), true);
    check_journal_read_only(producer.journal, before, entries, temp.journal_dir);
    CHECK_EQ(producer.sidecar.completed_digests, std::uint64_t{3});
}

TEST_CASE(R2B4B_normal_shutdown_then_new_process_replay) {
    TempDir temp;
    const auto producer = run_producer(temp, "multi_digest", false);
    CHECK_EQ(producer.exit_code, DWORD{0});
    const auto before = sha256_hex(producer.journal);
    const auto entries = directory_entries(temp.journal_dir);
    const auto events = r2b4b::main_events();
    const auto times = r2b4b::main_times();
    RecoveryRequest request;
    request.tag = "normal_shutdown";
    const auto result = run_recovery(temp, producer.journal, request);
    verify_complete(result, expected_state(events, times, events.size()), events.size(), true);
    check_journal_read_only(producer.journal, before, entries, temp.journal_dir);
    CHECK(producer.sidecar.checkpoint_present == false);
}

TEST_CASE(R2B4B_input_partial_write_tail_incomplete) {
    TempDir temp;
    const auto producer = run_producer(temp, "input_partial", true);
    const auto before = sha256_hex(producer.journal);
    const auto entries = directory_entries(temp.journal_dir);
    const auto events = r2b4b::main_events();
    const auto times = r2b4b::main_times();
    RecoveryRequest request;
    request.tag = "input_partial";
    const auto result = run_recovery(temp, producer.journal, request);
    verify_partial_tail_incomplete(result, expected_state(events, times, 2), 2);
    CHECK(result.tail_incomplete);
    CHECK_EQ(result.digest_records, std::uint64_t{0});
    CHECK(result.digest_absent);
    check_journal_read_only(producer.journal, before, entries, temp.journal_dir);
    CHECK_EQ(producer.sidecar.completed_events, std::uint64_t{2});
    CHECK_EQ(producer.sidecar.checkpoint_stage, std::string{"input_partial_write"});
    CHECK(!producer.sidecar.step_applied);
    CHECK(!producer.sidecar.input_durable);
}

TEST_CASE(R2B4B_input_durable_acked_step_file_equivalence) {
    TempDir durable_temp;
    const auto durable = run_producer(durable_temp, "input_durable_before_ack", true);
    TempDir acked_temp;
    const auto acked = run_producer(acked_temp, "input_acked_before_step", true);
    TempDir step_temp;
    const auto step = run_producer(step_temp, "step_before_decision", true);
    CHECK(read_bytes(durable.journal) == read_bytes(acked.journal));
    CHECK(read_bytes(acked.journal) == read_bytes(step.journal));

    RecoveryRequest request;
    request.tag = "equivalence";
    const auto durable_result = run_recovery(durable_temp, durable.journal, request);
    const auto acked_result = run_recovery(acked_temp, acked.journal, request);
    const auto step_result = run_recovery(step_temp, step.journal, request);

    const auto events = r2b4b::main_events();
    const auto times = r2b4b::main_times();
    const auto prefix = expected_state(events, times, 2);
    verify_partial_input_only_strict(durable_result, prefix, 2);
    verify_partial_input_only_strict(acked_result, prefix, 2);
    verify_partial_input_only_strict(step_result, prefix, 2);

    CHECK_EQ(durable_result.status, acked_result.status);
    CHECK_EQ(acked_result.status, step_result.status);
    CHECK_EQ(durable_result.failure, step_result.failure);
    CHECK_EQ(durable_result.canonical, step_result.canonical);
    CHECK_EQ(durable_result.applied_steps, step_result.applied_steps);
    CHECK_EQ(durable_result.decision_verified, step_result.decision_verified);
    CHECK_EQ(durable_result.input_only_applied, step_result.input_only_applied);

    CHECK(durable.sidecar.checkpoint_present);
    CHECK(durable.sidecar.input_durable);
    CHECK(!durable.sidecar.input_acknowledged);
    CHECK(!durable.sidecar.step_applied);
    CHECK_EQ(durable.sidecar.completed_steps, std::uint64_t{2});
    CHECK_EQ(durable.sidecar.checkpoint_canonical, prefix.canonical);

    CHECK(acked.sidecar.input_durable);
    CHECK(acked.sidecar.input_acknowledged);
    CHECK(!acked.sidecar.step_applied);
    CHECK_EQ(acked.sidecar.completed_steps, std::uint64_t{2});
    CHECK_EQ(acked.sidecar.checkpoint_canonical, prefix.canonical);

    CHECK(step.sidecar.input_durable);
    CHECK(step.sidecar.input_acknowledged);
    CHECK(step.sidecar.step_applied);
    CHECK_EQ(step.sidecar.completed_events, std::uint64_t{2});
    CHECK_EQ(step.sidecar.completed_steps, std::uint64_t{3});
    CHECK_EQ(step.sidecar.checkpoint_canonical,
             expected_state(events, times, 3).canonical);
    CHECK_EQ(step.sidecar.checkpoint_core_sequence, std::uint64_t{3});
}

TEST_CASE(R2B4B_input_only_strict_opt_in_and_required_digest) {
    TempDir temp;
    const auto producer = run_producer(temp, "input_acked_before_step", true);
    const auto before = sha256_hex(producer.journal);
    const auto entries = directory_entries(temp.journal_dir);
    const auto events = r2b4b::main_events();
    const auto times = r2b4b::main_times();
    const auto prefix = expected_state(events, times, 2);
    const auto applied = expected_state(events, times, 3);

    RecoveryRequest strict;
    strict.tag = "strict";
    verify_partial_input_only_strict(run_recovery(temp, producer.journal, strict), prefix, 2);

    RecoveryRequest opt_in;
    opt_in.mode = "reconstruct";
    opt_in.tag = "opt_in";
    verify_partial_input_only_opt_in(run_recovery(temp, producer.journal, opt_in), applied, 2);

    RecoveryRequest required;
    required.mode = "reconstruct";
    required.digest = "require";
    required.tag = "required_digest";
    const auto required_result = run_recovery(temp, producer.journal, required);
    verify_failed(required_result, ReplayFailure::DigestCoverageGap);

    check_journal_read_only(producer.journal, before, entries, temp.journal_dir);
    CHECK(producer.sidecar.input_acknowledged);
    CHECK(!producer.sidecar.step_applied);
}

TEST_CASE(R2B4B_decision_durable_then_crash) {
    TempDir normal_temp;
    const auto normal = run_producer(normal_temp, "multi", false);
    TempDir crash_temp;
    const auto crash = run_producer(crash_temp, "decision_durable", true);
    CHECK(read_bytes(normal.journal) == read_bytes(crash.journal));
    const auto before = sha256_hex(crash.journal);
    const auto entries = directory_entries(crash_temp.journal_dir);
    const auto events = r2b4b::main_events();
    const auto times = r2b4b::main_times();
    RecoveryRequest request;
    request.tag = "decision_durable";
    const auto result = run_recovery(crash_temp, crash.journal, request);
    verify_complete(result, expected_state(events, times, 3), 3, false);
    check_journal_read_only(crash.journal, before, entries, crash_temp.journal_dir);
    CHECK(crash.sidecar.decision_durable);
    CHECK(!crash.sidecar.state_digest_durable);
    CHECK_EQ(crash.sidecar.completed_events, std::uint64_t{2});
    CHECK_EQ(crash.sidecar.completed_steps, std::uint64_t{3});
    CHECK_EQ(crash.sidecar.completed_digests, std::uint64_t{0});
}

TEST_CASE(R2B4B_digest_durable_then_crash) {
    TempDir normal_temp;
    const auto normal = run_producer(normal_temp, "multi_digest", false);
    TempDir crash_temp;
    const auto crash = run_producer(crash_temp, "digest_durable", true);
    CHECK(read_bytes(normal.journal) == read_bytes(crash.journal));
    const auto before = sha256_hex(crash.journal);
    const auto entries = directory_entries(crash_temp.journal_dir);
    const auto events = r2b4b::main_events();
    const auto times = r2b4b::main_times();
    RecoveryRequest request;
    request.tag = "digest_durable";
    const auto result = run_recovery(crash_temp, crash.journal, request);
    verify_complete(result, expected_state(events, times, 3), 3, true);
    check_journal_read_only(crash.journal, before, entries, crash_temp.journal_dir);
    CHECK(crash.sidecar.state_digest_durable);
    CHECK_EQ(crash.sidecar.completed_digests, std::uint64_t{3});
}

TEST_CASE(R2B4B_complete_transactions_with_incomplete_digest_tail) {
    TempDir temp;
    const auto producer = run_producer(temp, "digest_partial", true);
    const auto before = sha256_hex(producer.journal);
    const auto entries = directory_entries(temp.journal_dir);
    const auto events = r2b4b::main_events();
    const auto times = r2b4b::main_times();
    const auto expected = expected_state(events, times, 3);

    RecoveryRequest strict;
    strict.tag = "strict";
    const auto result = run_recovery(temp, producer.journal, strict);
    verify_partial_tail_incomplete(result, expected, 3);
    CHECK_EQ(result.digest_records, std::uint64_t{2});
    CHECK_EQ(result.digest_verified, std::uint64_t{2});
    CHECK(!result.digest_absent);
    CHECK(result.digest_coverage_gap);
    CHECK(!result.digest_coverage_complete);
    CHECK(result.reservation_id_unverified);
    CHECK(result.decisions_complete);
    CHECK_EQ(result.decision_verified, std::uint64_t{3});

    RecoveryRequest required;
    required.digest = "require";
    required.tag = "required_digest";
    verify_failed(run_recovery(temp, producer.journal, required),
                  ReplayFailure::DigestCoverageGap);

    check_journal_read_only(producer.journal, before, entries, temp.journal_dir);
    CHECK_EQ(producer.sidecar.completed_events, std::uint64_t{2});
    CHECK_EQ(producer.sidecar.completed_steps, std::uint64_t{3});
    CHECK(producer.sidecar.step_applied);
    CHECK(producer.sidecar.decision_durable);
    CHECK(!producer.sidecar.state_digest_durable);
}

TEST_CASE(R2B4B_event_sequence_vs_journal_record_sequence) {
    TempDir temp;
    const auto producer = run_producer(temp, "multi_digest", false);
    const auto events = r2b4b::main_events();
    const auto times = r2b4b::main_times();
    RecoveryRequest request;
    request.tag = "sequence_separation";
    const auto result = run_recovery(temp, producer.journal, request);
    verify_complete(result, expected_state(events, times, 3), 3, true);
    CHECK_EQ(result.scan_verified_batches, std::uint64_t{10});
    CHECK_EQ(result.scan_verified_sequence, std::uint64_t{10});
    CHECK_EQ(result.replay_tail_verified_sequence, std::uint64_t{10});
    CHECK_EQ(result.last_verified_event_seq, std::uint64_t{3});
    CHECK(result.scan_verified_sequence != result.last_verified_event_seq);
    CHECK_EQ(result.input_records, std::uint64_t{3});
    CHECK_EQ(result.decision_records, std::uint64_t{3});
    CHECK_EQ(result.digest_records, std::uint64_t{3});
}

TEST_CASE(R2B4B_wrong_expected_identity) {
    TempDir temp;
    const auto producer = run_producer(temp, "single", false);
    const auto before = sha256_hex(producer.journal);
    const auto entries = directory_entries(temp.journal_dir);
    RecoveryRequest request;
    request.identity_journal = "r2b4b.wrong.journal";
    request.tag = "wrong_identity";
    const auto result = run_recovery(temp, producer.journal, request);
    verify_failed(result, ReplayFailure::IdentityMismatch);
    CHECK_EQ(result.diagnostic_field, std::string{"journal.identity"});
    check_journal_read_only(producer.journal, before, entries, temp.journal_dir);
}

TEST_CASE(R2B4B_wrong_expected_config) {
    TempDir temp;
    const auto producer = run_producer(temp, "single", false);
    const auto before = sha256_hex(producer.journal);
    const auto entries = directory_entries(temp.journal_dir);
    RecoveryRequest request;
    request.config_pin = "mismatch";
    request.tag = "wrong_config";
    const auto result = run_recovery(temp, producer.journal, request);
    verify_failed(result, ReplayFailure::ConfigMismatch);
    CHECK_EQ(result.diagnostic_field, std::string{"marker.config"});
    check_journal_read_only(producer.journal, before, entries, temp.journal_dir);
}

TEST_CASE(R2B4B_wrong_expected_run_id) {
    TempDir temp;
    const auto producer = run_producer(temp, "single", false);
    RecoveryRequest request;
    request.run_id = 2;
    request.tag = "wrong_run_id";
    const auto result = run_recovery(temp, producer.journal, request);
    verify_failed(result, ReplayFailure::IdentityMismatch);
    CHECK_EQ(result.diagnostic_field, std::string{"marker.run_id"});
    CHECK_EQ(result.diagnostic_event_seq, std::uint64_t{0});
}

TEST_CASE(R2B4B_digest_mismatch_mutation) {
    TempDir temp;
    const auto producer = run_producer(temp, "multi_digest", false);
    const auto original_before = sha256_hex(producer.journal);
    const auto bytes = read_bytes(producer.journal);
    const auto mutated = mutate_digest(bytes, 2, [](BusinessStateDigest& digest) {
        digest.canonical_crc32 ^= 1U;
    });
    const auto mutated_path = temp.obs_dir / "mutated_digest.journal";
    write_bytes(mutated_path, mutated);
    const auto mutated_before = sha256_hex(mutated_path);
    RecoveryRequest request;
    request.tag = "mutated_digest";
    const auto result = run_recovery(temp, mutated_path, request);
    verify_failed(result, ReplayFailure::DigestMismatch);
    CHECK_EQ(result.diagnostic_event_seq, std::uint64_t{2});
    CHECK_EQ(result.diagnostic_field, std::string{"digest.canonical_crc32"});
    CHECK_EQ(sha256_hex(mutated_path), mutated_before);
    CHECK_EQ(sha256_hex(producer.journal), original_before);
}

TEST_CASE(R2B4B_digest_core_sequence_zero_semantics) {
    TempDir temp;
    const auto producer = run_producer(temp, "core_sequence_zero", false);
    const auto original_before = sha256_hex(producer.journal);
    const auto events = r2b4b::core_sequence_zero_events();
    const auto times = r2b4b::core_sequence_zero_times();
    const auto expected = expected_state(events, times, 2);

    RecoveryRequest request;
    request.tag = "core_sequence_zero";
    const auto result = run_recovery(temp, producer.journal, request);
    verify_complete(result, expected, 2, true);
    CHECK_EQ(result.last_core_sequence, std::uint64_t{0});
    CHECK_EQ(result.last_ingress_sequence, std::uint64_t{2});

    const auto bytes = read_bytes(producer.journal);
    const auto digest = read_digest(bytes, 2);
    CHECK_EQ(digest.core_sequence, std::uint64_t{0});
    CHECK_EQ(digest.through_event_seq, std::uint64_t{2});
    const auto mutated = mutate_digest(bytes, 2, [](BusinessStateDigest& value) {
        value.core_sequence = 1;
    });
    const auto mutated_path = temp.obs_dir / "mutated_core_sequence.journal";
    write_bytes(mutated_path, mutated);
    RecoveryRequest mutated_request;
    mutated_request.tag = "mutated_core_sequence";
    const auto mutated_result = run_recovery(temp, mutated_path, mutated_request);
    verify_failed(mutated_result, ReplayFailure::DigestMismatch);
    CHECK_EQ(mutated_result.diagnostic_field, std::string{"digest.core_sequence"});
    CHECK_EQ(sha256_hex(producer.journal), original_before);
}

TEST_CASE(R2B4B_corrupt_batch_no_takeover_state) {
    TempDir temp;
    const auto producer = run_producer(temp, "multi", false);
    const auto bytes = read_bytes(producer.journal);
    const auto mutated = corrupt_last_batch_byte(bytes);
    const auto mutated_path = temp.obs_dir / "corrupt_batch.journal";
    write_bytes(mutated_path, mutated);
    const auto mutated_before = sha256_hex(mutated_path);
    RecoveryRequest request;
    request.tag = "corrupt_batch";
    const auto result = run_recovery(temp, mutated_path, request);
    verify_failed(result, ReplayFailure::JournalScan);
    CHECK_EQ(result.scan_status, static_cast<int>(JournalScanStatus::Corrupt));
    CHECK(!result.state_present);
    CHECK(result.diagnostic_only);
    CHECK_EQ(sha256_hex(mutated_path), mutated_before);
}

TEST_CASE(R2B4B_marker_partial_write_no_marker_state) {
    TempDir temp;
    const auto producer = run_producer(temp, "marker_partial", true);
    const auto before = sha256_hex(producer.journal);
    const auto entries = directory_entries(temp.journal_dir);
    RecoveryRequest request;
    request.tag = "marker_partial";
    const auto result = run_recovery(temp, producer.journal, request);
    CHECK_EQ(result.scan_status, static_cast<int>(JournalScanStatus::TailIncomplete));
    verify_failed(result, ReplayFailure::MissingMarker);
    CHECK_EQ(result.scan_verified_batches, std::uint64_t{0});
    check_journal_read_only(producer.journal, before, entries, temp.journal_dir);
    CHECK_EQ(producer.sidecar.checkpoint_stage, std::string{"marker_partial_write"});
    CHECK_EQ(producer.sidecar.completed_events, std::uint64_t{0});
}
