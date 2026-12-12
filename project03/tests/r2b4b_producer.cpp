// R2-B4B real producer child. It uses the production JournalCoordinator,
// JournalWorker, JournalWriter/JournalFile and business codec. Crash points are
// deterministic test-only stage hooks or a real partial-write seam; the process
// reports a phase token and then waits for the controller to terminate it.
#include "r2b4b_common.hpp"
#include "p03/journal_coordinator.hpp"
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <memory>
#include <mutex>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

namespace {

using namespace p03;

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

void block_for_termination() {
    for (;;) Sleep(INFINITE);
}

struct SharedState {
    std::mutex mutex;
    std::uint64_t completed_events{};
    std::uint64_t completed_steps{};
    std::uint64_t completed_digests{};
    std::uint64_t current_event_seq{};
    bool current_input_durable{};
    bool current_input_acknowledged{};
    bool current_step_applied{};
    bool current_decision_durable{};
    bool current_digest_durable{};
    std::string canonical;
    std::uint64_t final_event_seq{};
    std::uint64_t final_core_sequence{};
    std::uint64_t final_ingress_sequence{};
    std::string error;
};

r2b4b::Sidecar snapshot_locked(const SharedState& state, const std::string& scenario) {
    r2b4b::Sidecar value;
    value.scenario = scenario;
    value.completed_events = state.completed_events;
    value.completed_steps = state.completed_steps;
    value.completed_digests = state.completed_digests;
    value.checkpoint_event_seq = state.current_event_seq;
    value.input_durable = state.current_input_durable;
    value.input_acknowledged = state.current_input_acknowledged;
    value.step_applied = state.current_step_applied;
    value.decision_durable = state.current_decision_durable;
    value.state_digest_durable = state.current_digest_durable;
    value.checkpoint_canonical = state.canonical;
    value.final_canonical = state.canonical;
    value.final_event_seq = state.final_event_seq;
    value.final_core_sequence = state.final_core_sequence;
    value.final_ingress_sequence = state.final_ingress_sequence;
    value.error = state.error;
    return value;
}

struct PartialWriteIo final : p03::detail::JournalFileIo {
    HANDLE handle{INVALID_HANDLE_VALUE};
    std::filesystem::path phase;
    std::filesystem::path sidecar;
    std::string scenario;
    std::string stage_token;
    std::size_t target_write{};
    std::size_t writes{};
    std::shared_ptr<SharedState> shared;

    p03::detail::JournalIoCreate create_new(const std::filesystem::path& path,
                                            std::uint32_t& os_error) override {
        const HANDLE opened = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW,
                                          FILE_ATTRIBUTE_NORMAL | FILE_FLAG_WRITE_THROUGH,
                                          nullptr);
        if (opened == INVALID_HANDLE_VALUE) {
            os_error = static_cast<std::uint32_t>(GetLastError());
            return {{}, p03::JournalFileError::CreateFailed, os_error};
        }
        handle = opened;
        os_error = 0;
        return {opened, p03::JournalFileError::None, 0};
    }

    bool write(void*, std::span<const std::byte> data, std::size_t& written,
               std::uint32_t& os_error) override {
        ++writes;
        if (target_write != 0 && writes == target_write) {
            const std::size_t prefix = std::min<std::size_t>(
                data.size(), p03::journal_batch_header_size + 5U);
            DWORD count{};
            if (!WriteFile(handle, data.data(), static_cast<DWORD>(prefix), &count, nullptr)) {
                written = 0;
                os_error = static_cast<std::uint32_t>(GetLastError());
                return false;
            }
            (void)FlushFileBuffers(handle);
            r2b4b::Sidecar value;
            {
                std::lock_guard lock(shared->mutex);
                value = snapshot_locked(*shared, scenario);
            }
            value.checkpoint_present = true;
            value.checkpoint_stage = stage_token;
            value.completed_steps = value.completed_events + (value.step_applied ? 1U : 0U);
            value.completed_digests = value.completed_digests +
                (value.state_digest_durable ? 1U : 0U);
            write_text(sidecar, r2b4b::serialize_sidecar(value));
            write_text(phase, stage_token + "\n");
            block_for_termination();
        }
        DWORD count{};
        if (!WriteFile(handle, data.data(), static_cast<DWORD>(data.size()), &count, nullptr)) {
            written = 0;
            os_error = static_cast<std::uint32_t>(GetLastError());
            return false;
        }
        written = count;
        os_error = 0;
        return true;
    }

    bool flush(void*, std::uint32_t& os_error) override {
        if (!FlushFileBuffers(handle)) {
            os_error = static_cast<std::uint32_t>(GetLastError());
            return false;
        }
        os_error = 0;
        return true;
    }

    bool close(void*, std::uint32_t& os_error) override {
        if (handle == INVALID_HANDLE_VALUE) {
            os_error = 0;
            return true;
        }
        const bool ok = CloseHandle(handle) != FALSE;
        os_error = ok ? 0 : static_cast<std::uint32_t>(GetLastError());
        handle = INVALID_HANDLE_VALUE;
        return ok;
    }
};

struct Plan {
    std::vector<BusinessEvent> events;
    std::vector<LogicalTime> times;
    bool digest{};
    bool crash_checkpoint{};
    std::string target_stage;
    std::uint64_t target_event{};
    bool partial_write{};
    std::size_t target_write{};
    std::string phase_token;
};

Plan plan_for(const std::string& scenario) {
    Plan plan;
    if (scenario == "marker_only") {
        plan.phase_token = "done";
    } else if (scenario == "single") {
        plan.events = r2b4b::single_events();
        plan.times = r2b4b::single_times();
        plan.phase_token = "done";
    } else if (scenario == "multi") {
        plan.events = r2b4b::main_events();
        plan.times = r2b4b::main_times();
        plan.phase_token = "done";
    } else if (scenario == "multi_digest") {
        plan.events = r2b4b::main_events();
        plan.times = r2b4b::main_times();
        plan.digest = true;
        plan.phase_token = "done";
    } else if (scenario == "core_sequence_zero") {
        plan.events = r2b4b::core_sequence_zero_events();
        plan.times = r2b4b::core_sequence_zero_times();
        plan.digest = true;
        plan.phase_token = "done";
    } else if (scenario == "marker_durable") {
        plan.crash_checkpoint = true;
        plan.target_stage = "marker_durable_acked";
        plan.target_event = 0;
        plan.phase_token = "marker_durable_acked";
    } else if (scenario == "input_durable_before_ack") {
        plan.events = r2b4b::main_events();
        plan.times = r2b4b::main_times();
        plan.crash_checkpoint = true;
        plan.target_stage = "input_durable_before_ack";
        plan.target_event = 3;
        plan.phase_token = "input_durable_before_ack";
    } else if (scenario == "input_acked_before_step") {
        plan.events = r2b4b::main_events();
        plan.times = r2b4b::main_times();
        plan.crash_checkpoint = true;
        plan.target_stage = "input_acked_before_step";
        plan.target_event = 3;
        plan.phase_token = "input_acked_before_step";
    } else if (scenario == "step_before_decision") {
        plan.events = r2b4b::main_events();
        plan.times = r2b4b::main_times();
        plan.crash_checkpoint = true;
        plan.target_stage = "step_applied_before_decision";
        plan.target_event = 3;
        plan.phase_token = "step_applied_before_decision";
    } else if (scenario == "decision_durable") {
        plan.events = r2b4b::main_events();
        plan.times = r2b4b::main_times();
        plan.crash_checkpoint = true;
        plan.target_stage = "decision_durable_acked";
        plan.target_event = 3;
        plan.phase_token = "decision_durable_acked";
    } else if (scenario == "digest_durable") {
        plan.events = r2b4b::main_events();
        plan.times = r2b4b::main_times();
        plan.digest = true;
        plan.crash_checkpoint = true;
        plan.target_stage = "digest_durable_acked";
        plan.target_event = 3;
        plan.phase_token = "digest_durable_acked";
    } else if (scenario == "input_partial") {
        plan.events = r2b4b::main_events();
        plan.times = r2b4b::main_times();
        plan.partial_write = true;
        plan.target_write = 7;
        plan.phase_token = "input_partial_write";
    } else if (scenario == "digest_partial") {
        plan.events = r2b4b::main_events();
        plan.times = r2b4b::main_times();
        plan.digest = true;
        plan.partial_write = true;
        plan.target_write = 11;
        plan.phase_token = "digest_partial_write";
    } else if (scenario == "marker_partial") {
        plan.partial_write = true;
        plan.target_write = 2;
        plan.phase_token = "marker_partial_write";
    } else {
        plan.phase_token = "unknown_scenario";
    }
    return plan;
}

} // namespace

int wmain(int argc, wchar_t** argv) {
    const auto journal_text = argument(argc, argv, L"--journal");
    const auto scenario = narrow_ascii(argument(argc, argv, L"--scenario"));
    const auto phase_text = argument(argc, argv, L"--phase");
    const auto sidecar_text = argument(argc, argv, L"--sidecar");
    if (journal_text.empty() || scenario.empty() || phase_text.empty() || sidecar_text.empty()) {
        return 2;
    }
    const std::filesystem::path journal_path(journal_text);
    const std::filesystem::path phase_path(phase_text);
    const std::filesystem::path sidecar_path(sidecar_text);
    const Plan plan = plan_for(scenario);

    auto shared = std::make_shared<SharedState>();
    auto write_final_sidecar = [&]() {
        r2b4b::Sidecar value;
        {
            std::lock_guard lock(shared->mutex);
            value = snapshot_locked(*shared, scenario);
        }
        write_text(sidecar_path, r2b4b::serialize_sidecar(value));
    };
    auto fatal = [&](const std::string& message) {
        {
            std::lock_guard lock(shared->mutex);
            shared->error = message;
        }
        write_final_sidecar();
        write_text(phase_path, "fatal\n");
        return 3;
    };

    CoordinatorConfig coordinator_config;
    coordinator_config.require_state_digest_per_step = plan.digest;
    coordinator_config.worker_config.io = nullptr;
    std::shared_ptr<PartialWriteIo> partial_io;
    if (plan.partial_write) {
        partial_io = std::make_shared<PartialWriteIo>();
        partial_io->phase = phase_path;
        partial_io->sidecar = sidecar_path;
        partial_io->scenario = scenario;
        partial_io->stage_token = plan.phase_token;
        partial_io->target_write = plan.target_write;
        partial_io->shared = shared;
        coordinator_config.worker_config.io = partial_io;
    }
#ifdef P03_TESTING
    coordinator_config.checkpoint_hook = [&](const CoordinatorCheckpointFacts& facts) {
        {
            std::lock_guard lock(shared->mutex);
            shared->current_event_seq = facts.event_seq;
            shared->current_input_durable = facts.input_durable;
            shared->current_input_acknowledged = facts.input_acknowledged;
            shared->current_step_applied = facts.step_applied;
            shared->current_decision_durable = facts.decision_durable;
            shared->current_digest_durable = facts.state_digest_durable;
            if (facts.stage != nullptr && std::string_view(facts.stage) == "submit_complete") {
                shared->canonical = facts.canonical_state;
                shared->final_event_seq = facts.event_seq;
                shared->final_core_sequence = facts.core_sequence;
                shared->final_ingress_sequence = facts.ingress_sequence;
            } else if (shared->canonical.empty()) {
                shared->canonical = facts.canonical_state;
            }
        }
        if (!plan.crash_checkpoint || facts.stage == nullptr) return;
        if (facts.event_seq != plan.target_event) return;
        if (std::string_view(facts.stage) != plan.target_stage) return;
        r2b4b::Sidecar value;
        {
            std::lock_guard lock(shared->mutex);
            value = snapshot_locked(*shared, scenario);
        }
        value.checkpoint_present = true;
        value.checkpoint_stage = facts.stage;
        value.checkpoint_event_seq = facts.event_seq;
        value.input_durable = facts.input_durable;
        value.input_acknowledged = facts.input_acknowledged;
        value.step_applied = facts.step_applied;
        value.decision_durable = facts.decision_durable;
        value.state_digest_durable = facts.state_digest_durable;
        value.checkpoint_core_sequence = facts.core_sequence;
        value.checkpoint_ingress_sequence = facts.ingress_sequence;
        value.checkpoint_canonical = facts.canonical_state;
        value.completed_steps = value.completed_events + (facts.step_applied ? 1U : 0U);
        value.completed_digests = value.completed_digests +
            (facts.state_digest_durable ? 1U : 0U);
        write_text(sidecar_path, r2b4b::serialize_sidecar(value));
        write_text(phase_path, plan.phase_token + "\n");
        block_for_termination();
    };
#endif

    JournalCoordinator coordinator(r2b4b::config(), std::move(coordinator_config));
    const auto initialized = coordinator.initialize(journal_path);
    if (initialized != CoordinatorError::None) {
        return fatal("initialize error=" + std::to_string(static_cast<int>(initialized)));
    }
    for (std::size_t index = 0; index < plan.events.size(); ++index) {
        {
            std::lock_guard lock(shared->mutex);
            shared->current_event_seq = index + 1U;
            shared->current_input_durable = false;
            shared->current_input_acknowledged = false;
            shared->current_step_applied = false;
            shared->current_decision_durable = false;
            shared->current_digest_durable = false;
        }
        const auto result = coordinator.submit(plan.events[index], plan.times[index]);
        if (result.error != CoordinatorError::None) {
            return fatal("submit error=" + std::to_string(static_cast<int>(result.error)) +
                         " diagnostics=" + result.diagnostics);
        }
        if (plan.digest && !result.state_digest_durable) {
            return fatal("state digest not durable");
        }
        {
            std::lock_guard lock(shared->mutex);
            ++shared->completed_events;
            ++shared->completed_steps;
            if (result.state_digest_durable) ++shared->completed_digests;
        }
    }
    const auto stopped = coordinator.shutdown();
    if (!stopped.ok) {
        return fatal("shutdown failed");
    }
    write_final_sidecar();
    write_text(phase_path, "done\n");
    return 0;
}
