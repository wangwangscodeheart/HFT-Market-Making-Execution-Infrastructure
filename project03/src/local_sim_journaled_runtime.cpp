#include "p03/local_sim_journaled_runtime.hpp"
#include <limits>
#include <stdexcept>
#include <utility>

namespace p03 {
namespace {

std::uint64_t ns_since(std::chrono::steady_clock::time_point start) noexcept {
    return static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(
        std::chrono::steady_clock::now() - start).count());
}

LogicalTime saturating_add(LogicalTime base, LogicalTime delta) noexcept {
    if (base > std::numeric_limits<LogicalTime>::max() - delta) {
        return std::numeric_limits<LogicalTime>::max();
    }
    return base + delta;
}

JournalIdentity make_journal_identity(const LocalSimJournaledConfig& config) {
    return JournalIdentity{JournalId{"p03.journal." + std::to_string(config.core.instance)},
                           WriterEpoch{1}};
}

RunId make_run_id(const LocalSimJournaledConfig& config) {
    return RunId{config.profile.run_id};
}

BusinessScope make_scope(const LocalSimJournaledConfig& config) {
    return BusinessScope{config.core.anchor.account, config.core.contract.key(),
                         config.core.anchor.day, config.core.anchor.epoch};
}

CoordinatorConfig make_coordinator_config(const LocalSimJournaledConfig& config) {
    CoordinatorConfig coordinator;
    coordinator.worker_config.io = config.journal_io;
    return coordinator;
}

JournaledGateConfig make_gate_config(const LocalSimJournaledConfig& config,
                                     const JournalIdentity& journal_identity,
                                     const RunId& run, const BusinessScope& scope) {
    JournaledGateConfig gate;
    gate.instance = config.core.instance;
    gate.run = run;
    gate.scope = scope;
    gate.strategy = config.core.strategy;
    gate.dispatch_epoch = DispatchEpoch{config.profile.dispatch_epoch};
    gate.endpoint = DispatchEndpointKind::LocalSimulation;
    gate.simulation_profile = config.profile.simulation_profile;
    gate.simulation_session = config.profile.simulation_session;
    gate.journal_identity = journal_identity;
    gate.capacity = config.capacity;
    return gate;
}

} // namespace

LocalSimJournaledRuntime::LocalSimJournaledRuntime(LocalSimJournaledConfig config)
    : config_(std::move(config)),
      journal_identity_(make_journal_identity(config_)),
      run_(make_run_id(config_)),
      scope_(make_scope(config_)),
      strategy_(config_.core.strategy),
      coordinator_(config_.core, make_coordinator_config(config_)),
      venue_(config_.peer),
      gate_(make_gate_config(config_, journal_identity_, run_, scope_)) {}

r3::CertificateEvidenceFence LocalSimJournaledRuntime::make_fence(
    const CoordinatorSnapshot& snapshot) const {
    r3::CertificateEvidenceFence fence;
    fence.journal = journal_identity_;
    fence.run = run_;
    fence.account = r3b0::ExternalAccountIdentity{scope_.account, "LOCAL", "LocalSim"};
    fence.day = scope_.day;
    fence.contracts = {config_.core.contract.key()};
    fence.recovery_epoch = config_.profile.recovery_epoch;
    fence.loss_generation = config_.profile.loss_generation;
    fence.latch_version = config_.profile.latch_version;
    fence.last_event_seq = snapshot.last_acknowledged_event_seq;
    fence.last_core_sequence = 0;
    fence.last_ingress_sequence = 0;
    fence.coverage_version = 1;
    fence.observation_version = 1;
    fence.profile_version = config_.profile.simulation_profile;
    fence.source_session = SourceSessionIdentity{config_.profile.simulation_profile,
                                                config_.profile.simulation_session,
                                                config_.profile.session_epoch};
    fence.valid_until = 0;
    return fence;
}

Error LocalSimJournaledRuntime::update_gate_evidence() {
    const auto snapshot = coordinator_.snapshot();
    JournaledGateJournalEvidence journal;
    journal.identity = snapshot.worker_snapshot.identity;
    journal.worker_state = snapshot.worker_snapshot.state;
    journal.faulted = snapshot.worker_snapshot.fault.has_value();
    journal.snapshot_version = snapshot.worker_snapshot.snapshot_version;
    journal.acknowledged_sequence = snapshot.worker_snapshot.acknowledged_sequence;
    journal.durable_sequence = snapshot.worker_snapshot.last_durable
        ? snapshot.worker_snapshot.last_durable->last.value
        : 0;
    journal.last_decision_boundary = snapshot.last_decision_boundary;
    JournaledGateRecoveryEvidence recovery;
    recovery.recovery_epoch = config_.profile.recovery_epoch;
    recovery.loss_generation = config_.profile.loss_generation;
    recovery.latch_version = config_.profile.latch_version;
    recovery.kill_active = gate_.kill_active();
    recovery.production_certificate_valid = false;
    recovery.fence = make_fence(snapshot);
    return gate_.update_evidence(journal, recovery);
}

Error LocalSimJournaledRuntime::start(std::filesystem::path journal_path) {
    journal_path_ = std::move(journal_path);
    const auto initialized = coordinator_.initialize(journal_path_);
    if (initialized != CoordinatorError::None) return Error::Blocked;
    started_ = true;
    return update_gate_evidence();
}

StepExecutionResult LocalSimJournaledRuntime::reference_mark(Ticks price, LogicalTime at) {
    StepExecutionResult result;
    if (!started_) {
        result.error = CoordinatorError::NotInitialized;
        return result;
    }
    result = coordinator_.submit(ReferenceMark{price}, at);
    const auto gate_error = update_gate_evidence();
    if (gate_error != Error::None && result.error == CoordinatorError::None) {
        result.error = CoordinatorError::StepError;
        result.diagnostics = "gate evidence update failed";
    }
    return result;
}

std::optional<DispatchAuthorizationFact> LocalSimJournaledRuntime::make_authorization(
    const StepExecutionResult& result, OrderId order, LogicalTime at,
    const CoordinatorSnapshot& snapshot, bool cancel) const {
    (void)cancel;
    if (!result.step_result.command.valid() || !order.valid() ||
        !snapshot.last_input_boundary || snapshot.last_input_boundary->writer != journal_identity_) {
        return std::nullopt;
    }
    DispatchAuthorizationFact fact;
    fact.authorization = DispatchAuthorizationId{result.step_result.command.instance,
                                                  result.step_result.command.serial};
    fact.command = result.step_result.command;
    fact.order = order;
    fact.reservation = ReservationId{order.instance, order.serial + 1};
    fact.run = run_;
    fact.scope = scope_;
    fact.dispatch_epoch = DispatchEpoch{config_.profile.dispatch_epoch};
    fact.required_prefix = RequiredJournalPrefix{journal_identity_,
                                                 snapshot.last_input_boundary->last};
    fact.expires_at = saturating_add(at, config_.profile.authorization_ttl);
    fact.strategy = strategy_;
    if (fact.validate_shape() != Error::None) return std::nullopt;
    return fact;
}

Error LocalSimJournaledRuntime::apply_reports(const SimReply& reply, LogicalTime at,
                                              std::vector<StepExecutionResult>& results) {
    Error first_error = Error::None;
    for (const auto& event : reply.reports) {
        const auto result = coordinator_.submit(event, at);
        results.push_back(result);
        if ((result.error != CoordinatorError::None || !result.step_result.applied) &&
            first_error == Error::None) {
            first_error = Error::Blocked;
        }
    }
    const auto gate_error = update_gate_evidence();
    if (first_error == Error::None && gate_error != Error::None) return gate_error;
    return first_error;
}

LocalSimJournaledRuntime::OrderResult LocalSimJournaledRuntime::submit_order(
    const SubmitOrder& order, LogicalTime at) {
    const auto total_start = std::chrono::steady_clock::now();
    OrderResult result;
    if (!started_) {
        result.error = Error::Blocked;
        result.detail = "runtime not started";
        return result;
    }
    const auto journal_start = std::chrono::steady_clock::now();
    const auto core_result = coordinator_.submit(order, at);
    result.timing.journal_input_ns = ns_since(journal_start);
    const auto gate_update_start = std::chrono::steady_clock::now();
    const auto gate_update = update_gate_evidence();
    result.timing.gate_update_ns = ns_since(gate_update_start);
    if (core_result.error != CoordinatorError::None || !core_result.step_result.applied ||
        core_result.step_result.error != Error::None || !core_result.step_result.order ||
        !core_result.input_acknowledged || !core_result.decision_durable) {
        result.error = core_result.step_result.error != Error::None
            ? core_result.step_result.error
            : (gate_update != Error::None ? gate_update : Error::Blocked);
        result.detail = core_result.diagnostics;
        return result;
    }
    result.order = *core_result.step_result.order;
    if (gate_update != Error::None) {
        result.error = gate_update;
        result.gate_reason = gate_.last_reason();
        result.detail = "journal gate evidence update failed";
        return result;
    }
    const auto snapshot = coordinator_.snapshot();
    const auto authorization = make_authorization(core_result, *result.order, at, snapshot, false);
    if (!authorization) {
        result.error = Error::Blocked;
        result.gate_reason = JournaledGateReason::JournalNotAcknowledged;
        result.detail = "journal authorization prefix unavailable";
        return result;
    }
    SimulationDispatchAuthorization simulation;
    simulation.authorization = *authorization;
    simulation.simulation_profile = config_.profile.simulation_profile;
    simulation.simulation_session = config_.profile.simulation_session;
    simulation.recovery_epoch = config_.profile.recovery_epoch;
    simulation.loss_generation = config_.profile.loss_generation;
    simulation.latch_version = config_.profile.latch_version;
    simulation.evidence_fence = make_fence(snapshot);
    simulation.cancel = false;
    simulation.simulation_only = true;
    simulation.production_trust = false;
    const auto enqueue_start = std::chrono::steady_clock::now();
    const auto enqueued = gate_.enqueue_simulation(simulation);
    result.timing.gate_enqueue_ns = ns_since(enqueue_start);
    if (enqueued.error != Error::None || !enqueued.permit) {
        result.error = enqueued.error != Error::None ? enqueued.error : Error::Blocked;
        result.gate_reason = enqueued.reason;
        result.detail = "gate enqueue rejected";
        return result;
    }
    result.permit = *enqueued.permit;
    const auto claim_start = std::chrono::steady_clock::now();
    const auto claim_error = gate_.claim(*result.permit, at);
    result.timing.gate_claim_ns = ns_since(claim_start);
    if (const auto error = claim_error; error != Error::None) {
        result.error = error;
        result.gate_reason = gate_.last_reason();
        result.detail = "gate claim rejected";
        (void)gate_.abort_before_call(*result.permit);
        return result;
    }
    const auto commit_start = std::chrono::steady_clock::now();
    const auto commit_error = gate_.try_commit_call(*result.permit, at);
    result.timing.gate_commit_ns = ns_since(commit_start);
    if (const auto error = commit_error; error != Error::None) {
        result.error = error;
        result.gate_reason = gate_.last_reason();
        result.detail = "gate commit rejected";
        return result;
    }
    result.called = true;
    SimOrderRequest request;
    request.order = *result.order;
    request.intent = order.intent;
    request.strategy = order.strategy.value_or(strategy_);
    request.client_id = order.client_id;
    SimReply reply;
    const auto venue_start = std::chrono::steady_clock::now();
    try {
        reply = venue_.receive(request);
    } catch (...) {
        (void)gate_.mark_call_unknown(*result.permit);
        result.unknown = true;
        result.error = Error::Blocked;
        result.detail = "LocalSim receive exception";
        (void)update_gate_evidence();
        return result;
    }
    (void)gate_.call_returned(*result.permit, reply.error);
    result.timing.venue_call_ns = ns_since(venue_start);
    result.venue_reply = reply;
    result.error = reply.error;
    const auto report_start = std::chrono::steady_clock::now();
    const auto report_error = apply_reports(reply, at, result.reports);
    result.timing.report_ns = ns_since(report_start);
    if (result.error == Error::None && report_error != Error::None) result.error = report_error;
    result.timing.total_ns = ns_since(total_start);
    return result;
}

LocalSimJournaledRuntime::OrderResult LocalSimJournaledRuntime::cancel(
    OrderId order, CancelActionId action, LogicalTime at) {
    OrderResult result;
    if (!started_) {
        result.error = Error::Blocked;
        result.detail = "runtime not started";
        return result;
    }
    const auto core_result = coordinator_.submit(RequestCancel{order}, at);
    const auto gate_update_start = std::chrono::steady_clock::now();
    const auto gate_update = update_gate_evidence();
    result.timing.gate_update_ns = ns_since(gate_update_start);
    if (core_result.error != CoordinatorError::None || !core_result.step_result.applied ||
        core_result.step_result.error != Error::None || !core_result.input_acknowledged ||
        !core_result.decision_durable) {
        result.error = core_result.step_result.error != Error::None
            ? core_result.step_result.error
            : (gate_update != Error::None ? gate_update : Error::Blocked);
        result.detail = "cancel journal step failed";
        return result;
    }
    result.order = order;
    if (gate_update != Error::None) {
        result.error = gate_update;
        result.gate_reason = gate_.last_reason();
        result.detail = "journal gate evidence update failed";
        return result;
    }
    const auto snapshot = coordinator_.snapshot();
    const auto authorization = make_authorization(core_result, order, at, snapshot, true);
    if (!authorization) {
        result.error = Error::Blocked;
        result.gate_reason = JournaledGateReason::JournalNotAcknowledged;
        result.detail = "cancel authorization prefix unavailable";
        return result;
    }
    SimulationDispatchAuthorization simulation;
    simulation.authorization = *authorization;
    simulation.simulation_profile = config_.profile.simulation_profile;
    simulation.simulation_session = config_.profile.simulation_session;
    simulation.recovery_epoch = config_.profile.recovery_epoch;
    simulation.loss_generation = config_.profile.loss_generation;
    simulation.latch_version = config_.profile.latch_version;
    simulation.evidence_fence = make_fence(snapshot);
    simulation.cancel = true;
    simulation.simulation_only = true;
    simulation.production_trust = false;
    const auto enqueue_start = std::chrono::steady_clock::now();
    const auto enqueued = gate_.enqueue_simulation(simulation);
    result.timing.gate_enqueue_ns = ns_since(enqueue_start);
    if (enqueued.error != Error::None || !enqueued.permit) {
        result.error = enqueued.error != Error::None ? enqueued.error : Error::Blocked;
        result.gate_reason = enqueued.reason;
        result.detail = "cancel gate enqueue rejected";
        return result;
    }
    result.permit = *enqueued.permit;
    const auto claim_start = std::chrono::steady_clock::now();
    const auto claim_error = gate_.claim(*result.permit, at);
    result.timing.gate_claim_ns = ns_since(claim_start);
    if (const auto error = claim_error; error != Error::None) {
        result.error = error;
        result.gate_reason = gate_.last_reason();
        result.detail = "cancel gate claim rejected";
        (void)gate_.abort_before_call(*result.permit);
        return result;
    }
    const auto commit_start = std::chrono::steady_clock::now();
    const auto commit_error = gate_.try_commit_call(*result.permit, at);
    result.timing.gate_commit_ns = ns_since(commit_start);
    if (const auto error = commit_error; error != Error::None) {
        result.error = error;
        result.gate_reason = gate_.last_reason();
        result.detail = "cancel gate commit rejected";
        return result;
    }
    result.called = true;
    SimReply reply;
    try {
        reply = venue_.cancel(order, action);
    } catch (...) {
        (void)gate_.mark_call_unknown(*result.permit);
        result.unknown = true;
        result.error = Error::Blocked;
        result.detail = "LocalSim cancel exception";
        (void)update_gate_evidence();
        return result;
    }
    (void)gate_.call_returned(*result.permit, reply.error);
    result.venue_reply = reply;
    result.error = reply.error;
    const auto report_error = apply_reports(reply, at, result.reports);
    if (result.error == Error::None && report_error != Error::None) result.error = report_error;
    return result;
}

LocalSimJournaledRuntime::OrderResult LocalSimJournaledRuntime::execute_fill(
    OrderId order, std::string trade_id, Lots quantity, Ticks price, LogicalTime at) {
    OrderResult result;
    if (!started_) {
        result.error = Error::Blocked;
        result.detail = "runtime not started";
        return result;
    }
    result.order = order;
    SimReply reply;
    try {
        reply = venue_.execute_fill(order, std::move(trade_id), quantity, price);
    } catch (...) {
        result.error = Error::Blocked;
        result.detail = "LocalSim fill exception";
        return result;
    }
    result.venue_reply = reply;
    result.error = reply.error;
    const auto report_error = apply_reports(reply, at, result.reports);
    if (result.error == Error::None && report_error != Error::None) result.error = report_error;
    return result;
}

StepExecutionResult LocalSimJournaledRuntime::kill(LogicalTime at) {
    gate_.kill();
    StepExecutionResult result;
    if (!started_) {
        result.error = CoordinatorError::NotInitialized;
        return result;
    }
    result = coordinator_.submit(KillRequested{}, at);
    (void)update_gate_evidence();
    return result;
}

Error LocalSimJournaledRuntime::shutdown() {
    gate_.kill();
    const auto stopped = coordinator_.shutdown();
    return stopped.ok ? Error::None : Error::Blocked;
}

SimQueryResult LocalSimJournaledRuntime::query(QueryId query_id) const {
    return venue_.query(query_id);
}

JournaledGateSnapshot LocalSimJournaledRuntime::gate_snapshot() const {
    return gate_.snapshot();
}

CoordinatorSnapshot LocalSimJournaledRuntime::coordinator_snapshot() const {
    return coordinator_.snapshot();
}

} // namespace p03






