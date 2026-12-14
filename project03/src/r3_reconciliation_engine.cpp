#include "p03/r3_reconciliation_engine.hpp"
#include <algorithm>
#include <map>
#include <new>
#include <stdexcept>
#include <utility>

namespace p03 {
namespace r3 {
using namespace r3b0;
namespace {

void add_issue(ReconciliationDomainResult& domain, EvidenceError error,
               std::string field, std::string detail, bool blocking) {
    domain.issues.push_back(ReconciliationIssue{error, domain.domain, std::move(field),
                                                std::move(detail), blocking});
}

void finish(ReconciliationDomainResult& domain) {
    if (std::any_of(domain.issues.begin(), domain.issues.end(),
                    [](const ReconciliationIssue& issue) { return issue.blocking; })) {
        domain.status = DomainStatus::Failed;
    } else if (!domain.issues.empty()) {
        domain.status = DomainStatus::NeedsReview;
    } else {
        domain.status = DomainStatus::Consistent;
    }
}

bool same_account(const std::string& left, const std::string& right) noexcept {
    return left == right;
}

bool terminal(ExecutionState state) noexcept {
    return state == ExecutionState::Filled || state == ExecutionState::Canceled ||
        state == ExecutionState::Rejected || state == ExecutionState::NotSent;
}

bool status_matches(ExecutionState local, ExternalOrderStatus external) noexcept {
    switch (external) {
    case ExternalOrderStatus::Working:
        return local == ExecutionState::Working;
    case ExternalOrderStatus::PartiallyFilled:
        return local == ExecutionState::PartiallyFilled;
    case ExternalOrderStatus::Filled:
        return local == ExecutionState::Filled;
    case ExternalOrderStatus::Canceled:
        return local == ExecutionState::Canceled;
    case ExternalOrderStatus::Rejected:
        return local == ExecutionState::Rejected;
    case ExternalOrderStatus::Unknown:
        return false;
    }
    return false;
}

void add_identity_alias(ReconciliationDomainResult& domain,
                        const InternalOrderSnapshot& local,
                        const OrderObservationFact& external) {
    if (!local.external_identity || !external.external_order) return;
    const auto match = compare_external_aliases(*local.external_identity,
                                                SourceSessionIdentity{"local", "local", 1},
                                                *external.external_order,
                                                external.source_session);
    if (match == ExternalAliasMatch::Mismatch) {
        add_issue(domain, EvidenceError::WrongIdentity, "order.external_alias",
                  "external alias conflicts with local order", true);
    }
}

} // namespace

std::string_view reconciliation_status_name(ReconciliationStatus status) noexcept {
    switch (status) {
    case ReconciliationStatus::Reconciled: return "Reconciled";
    case ReconciliationStatus::NeedsReview: return "NeedsReview";
    case ReconciliationStatus::Failed: return "Failed";
    }
    return "InvalidStatus";
}

std::string_view reconciliation_domain_name(ReconciliationDomain domain) noexcept {
    switch (domain) {
    case ReconciliationDomain::Internal: return "Internal";
    case ReconciliationDomain::Identity: return "Identity";
    case ReconciliationDomain::Coverage: return "Coverage";
    case ReconciliationDomain::Orders: return "Orders";
    case ReconciliationDomain::Trades: return "Trades";
    case ReconciliationDomain::Positions: return "Positions";
    case ReconciliationDomain::Funds: return "Funds";
    case ReconciliationDomain::UnknownSend: return "UnknownSend";
    case ReconciliationDomain::Audit: return "Audit";
    case ReconciliationDomain::KillLatch: return "KillLatch";
    }
    return "InvalidDomain";
}

std::string_view domain_status_name(DomainStatus status) noexcept {
    switch (status) {
    case DomainStatus::Consistent: return "Consistent";
    case DomainStatus::NeedsReview: return "NeedsReview";
    case DomainStatus::Failed: return "Failed";
    }
    return "InvalidStatus";
}

ReconciliationInternalSnapshot make_internal_snapshot(
    const ReplayResult& replay, const RecoveryIdentityFact& identity) {
    ReconciliationInternalSnapshot snapshot;
    snapshot.replay_status = replay.status;
    snapshot.replay_failure = replay.failure;
    snapshot.journal = identity.journal;
    snapshot.run = identity.run;
    snapshot.marker_run_id = replay.marker.run_id;
    snapshot.instance = identity.instance;
    snapshot.day = identity.day;
    snapshot.account = identity.account.account;
    snapshot.contract = identity.contract;
    snapshot.config_digest = replay.marker.config_digest;
    snapshot.recovery_epoch = replay.marker.recovery_epoch;
    snapshot.loss_generation = replay.marker.loss_generation;
    snapshot.latch_version = replay.marker.latch_version;
    snapshot.decisions_complete = replay.coverage.decisions_complete;
    snapshot.digest_coverage_complete = replay.coverage.digest_coverage_complete;
    snapshot.last_event_seq = replay.coverage.last_verified_event_seq;
    snapshot.last_core_sequence = replay.coverage.last_applied_event_seq;
    snapshot.canonical_size = replay.final_canonical_size;
    snapshot.canonical_crc32 = replay.final_canonical_crc32;
    if (replay.state_view == nullptr) return snapshot;
    try {
        const auto& state = replay.state_view->state();
        snapshot.available = true;
        snapshot.last_event_seq = replay.state_view->last_event_seq();
        snapshot.last_core_sequence = replay.state_view->last_core_sequence();
        snapshot.last_ingress_sequence = replay.state_view->last_ingress_sequence();
        snapshot.position.anchor = state.positions.anchor();
        snapshot.position.contract = InstrumentKey{identity.contract.exchange,
                                                   snapshot.position.anchor.instrument};
        snapshot.position.booked = state.positions.booked();
        snapshot.position.frozen = state.positions.frozen();
        snapshot.positions.push_back(snapshot.position);
        snapshot.day = snapshot.position.anchor.day;
        snapshot.account = snapshot.position.anchor.account;
        snapshot.contract.instrument = snapshot.position.anchor.instrument;
        snapshot.contracts = {snapshot.contract};
        snapshot.funds.view = state.funds.view();
        snapshot.funds.observation_present = state.funds.observation().has_value();
        if (state.funds.observation()) {
            snapshot.funds.external_available = state.funds.observation()->external_available;
            snapshot.funds.position_epoch = state.funds.observation()->position_epoch;
            snapshot.funds.available = state.funds.observation()->external_available;
        }
        snapshot.fault = state.runtime_fault;
        snapshot.mode = state.mode;
        snapshot.unknown_exposure = state.unknown_exposure;
        snapshot.risk_deficit = state.risk_deficit;
        snapshot.evidence_loss_count = state.evidence_loss_count;
        for (const auto& [order_id, order] : state.orders) {
            InternalOrderSnapshot item;
            item.id = order_id;
            item.reservation = order.reservation();
            item.client_id = order.client_id();
            item.strategy = order.strategy();
            item.intent = order.intent();
            item.booked = order.booked();
            item.parts = order.parts();
            item.execution = order.execution();
            item.cancel = order.cancel();
            item.consistency = order.consistency();
            item.external_identity = order.external_identity();
            snapshot.orders.push_back(std::move(item));
        }
        for (const auto& [key, record] : state.executions.records()) {
            (void)key;
            snapshot.trades.push_back(InternalTradeSnapshot{record.trade, record.disposition});
        }
    } catch (...) {
        snapshot.available = false;
        snapshot.replay_failure = ReplayFailure::InternalFailure;
    }
    return snapshot;
}

static ReconciliationResult reconcile_impl(const ReconciliationRequest& request) {
    ReconciliationResult result;
    const auto oversized =
        request.unknown_sends.size() > max_container_items ||
        request.external.coverages.size() > max_container_items ||
        request.external.orders.size() > max_container_items ||
        request.external.trades.size() > max_container_items ||
        request.external.positions.size() > max_container_items ||
        request.external.funds.size() > max_container_items ||
        request.external.unknown_sends.size() > max_container_items ||
        request.internal.orders.size() > max_container_items ||
        request.internal.trades.size() > max_container_items ||
        request.internal.positions.size() > max_container_items;
    if (oversized) {
        result.status = ReconciliationStatus::Failed;
        result.blocking_issue_count = 1;
        return result;
    }
    result.synthetic_evidence = request.external.synthetic_source &&
        synthetic_origin(request.coverage_acceptance.origin);
    result.external_coverage_accepted = request.coverage_acceptance.accepted;

    ReconciliationDomainResult internal{ReconciliationDomain::Internal,
                                        DomainStatus::Consistent, {}};
    ReconciliationDomainResult identity_domain{ReconciliationDomain::Identity,
                                               DomainStatus::Consistent, {}};
    ReconciliationDomainResult coverage_domain{ReconciliationDomain::Coverage,
                                               DomainStatus::Consistent, {}};
    ReconciliationDomainResult orders{ReconciliationDomain::Orders,
                                      DomainStatus::Consistent, {}};
    ReconciliationDomainResult trades{ReconciliationDomain::Trades,
                                      DomainStatus::Consistent, {}};
    ReconciliationDomainResult positions{ReconciliationDomain::Positions,
                                          DomainStatus::Consistent, {}};
    ReconciliationDomainResult funds{ReconciliationDomain::Funds,
                                     DomainStatus::Consistent, {}};
    ReconciliationDomainResult unknown_domain{ReconciliationDomain::UnknownSend,
                                              DomainStatus::Consistent, {}};
    ReconciliationDomainResult audit_domain{ReconciliationDomain::Audit,
                                            DomainStatus::Consistent, {}};
    ReconciliationDomainResult kill_domain{ReconciliationDomain::KillLatch,
                                           DomainStatus::Consistent, {}};

    // Internal / R2 projection.
    if (request.internal.replay_status == ReplayStatus::Failed) {
        add_issue(internal, EvidenceError::NeedsReview, "replay.status",
                  "R2 replay failed", true);
    } else if (!request.internal.available) {
        add_issue(internal, EvidenceError::NeedsReview, "replay.state",
                  "no replay state view", false);
    } else if (request.internal.replay_status != ReplayStatus::Complete) {
        add_issue(internal, EvidenceError::Incomplete, "replay.status",
                  "R2 replay is not Complete", false);
    }
    if (!request.internal.decisions_complete) {
        add_issue(internal, EvidenceError::Incomplete, "replay.decisions",
                  "decisions not complete", false);
    }
    if (!request.internal.digest_coverage_complete) {
        add_issue(internal, EvidenceError::CoverageUnknown, "replay.digest",
                  "canonical/digest coverage not complete", false);
    }
    if (request.internal.unknown_exposure) {
        add_issue(internal, EvidenceError::NeedsReview, "core.unknown_exposure",
                  "unknown exposure remains", false);
    }
    if (request.internal.risk_deficit) {
        add_issue(internal, EvidenceError::NeedsReview, "core.risk_deficit",
                  "risk deficit remains", false);
    }
    if (request.internal.evidence_loss_count != 0) {
        add_issue(internal, EvidenceError::NeedsReview, "core.evidence_loss",
                  "evidence loss count nonzero", false);
    }
    if (request.internal.fault.reasons != 0) {
        add_issue(internal, EvidenceError::NeedsReview, "core.runtime_fault",
                  "runtime fault/latch active", false);
    }
    finish(internal);

    // Identity.
    const auto identity_error = validate_recovery_identity(request.identity);
    if (identity_error != EvidenceError::None) {
        add_issue(identity_domain, identity_error, "identity", "invalid recovery identity", true);
    }
    if (request.identity.provenance == IdentityProvenance::TrustedProduction) {
        add_issue(identity_domain, EvidenceError::UntrustedSource, "identity.provenance",
                  "production trust is unavailable", true);
    }
    if (request.identity.run.value != std::to_string(request.internal.marker_run_id)) {
        add_issue(identity_domain, EvidenceError::WrongIdentity, "identity.run",
                  "run does not match marker", true);
    }
    if (request.identity.instance != request.internal.instance) {
        add_issue(identity_domain, EvidenceError::WrongIdentity, "identity.instance",
                  "instance mismatch", true);
    }
    if (request.identity.day != request.internal.day ||
        !same_account(request.identity.account.account, request.internal.account) ||
        request.identity.contract != request.internal.contract) {
        add_issue(identity_domain, EvidenceError::WrongIdentity, "identity.scope",
                  "account/day/contract mismatch", true);
    }
    if (request.identity.config.config_crc32 != request.internal.config_digest) {
        add_issue(identity_domain, EvidenceError::WrongIdentity, "identity.config",
                  "config digest mismatch", true);
    }
    if (request.identity.recovery_epoch.value != request.internal.recovery_epoch ||
        request.identity.loss_generation.value != request.internal.loss_generation ||
        request.identity.latch_version.value != request.internal.latch_version) {
        add_issue(identity_domain, EvidenceError::EpochRegression, "identity.generation",
                  "recovery/loss/latch mismatch", true);
    }
    finish(identity_domain);

    // Coverage.
    if (!request.coverage_acceptance.accepted) {
        add_issue(coverage_domain, EvidenceError::NeedsReview, "coverage.acceptance",
                  "external coverage scope not accepted", false);
    } else if (request.coverage_acceptance.basis.empty() ||
               request.coverage_acceptance.version == 0) {
        add_issue(coverage_domain, EvidenceError::MissingRequired, "coverage.acceptance",
                  "acceptance evidence incomplete", false);
    }
    if (!synthetic_origin(request.coverage_acceptance.origin)) {
        add_issue(coverage_domain, EvidenceError::UntrustedSource, "coverage.origin",
                  "B2 only accepts synthetic test coverage", false);
    }
    switch (request.external.status) {
    case ExternalFactReadStatus::FactsValidated:
        break;
    case ExternalFactReadStatus::Conflict:
    case ExternalFactReadStatus::InvalidEvidence:
    case ExternalFactReadStatus::ResourceFailure:
        add_issue(coverage_domain, EvidenceError::Conflict, "external.status",
                  std::string(external_fact_read_status_name(request.external.status)), true);
        break;
    default:
        add_issue(coverage_domain, EvidenceError::NeedsReview, "external.status",
                  std::string(external_fact_read_status_name(request.external.status)), false);
        break;
    }
    if (!request.external.synthetic_source) {
        add_issue(coverage_domain, EvidenceError::UntrustedSource, "external.source",
                  "external source is not synthetic test evidence", false);
    }
    if (!request.external.query_completed || !request.external.all_coverages_query_completed) {
        add_issue(coverage_domain, EvidenceError::CoverageUnknown, "external.coverage",
                  "query is not complete", false);
    }
    if (request.external.empty_response) {
        add_issue(coverage_domain, EvidenceError::NotQueried, "external.empty",
                  "empty response does not prove absence", false);
    }
    if (request.external.has_conflict || !request.external.all_facts_valid) {
        add_issue(coverage_domain, EvidenceError::Conflict, "external.facts",
                  "external facts are incomplete or conflicting", true);
    }
    if (request.external.boundary_relation != CoverageBoundaryRelation::CompatibleIdentityOnly) {
        add_issue(coverage_domain, EvidenceError::Conflict, "external.boundary",
                  "coverage boundaries are not compatible", true);
    }
    const std::vector<InstrumentKey> internal_contracts =
        request.internal.contracts.empty()
            ? std::vector<InstrumentKey>{request.internal.contract}
            : request.internal.contracts;
    for (const auto& coverage : request.external.coverages) {
        if (validate_query_coverage(coverage) != EvidenceError::None ||
            !coverage.fact.identity.account.empty() && coverage.fact.identity.account != request.identity.account.account ||
            coverage.fact.identity.run != request.identity.run ||
            coverage.fact.identity.recovery_epoch != request.identity.recovery_epoch ||
            coverage.fact.identity.loss_generation != request.identity.loss_generation ||
            !(coverage.fact.identity.source_session == request.identity.external_session)) {
            add_issue(coverage_domain, EvidenceError::WrongIdentity, "external.coverage.identity",
                      "coverage identity mismatch", true);
        }
        if (assess_query_coverage(coverage) != QueryCoverageAssessment::QueryCompleted) {
            add_issue(coverage_domain, EvidenceError::NeedsReview, "external.coverage.assessment",
                      std::string(query_coverage_assessment_name(assess_query_coverage(coverage))),
                      false);
        }
        if (coverage.fact.profile_version != request.identity.config.profile_version) {
            add_issue(coverage_domain, EvidenceError::WrongIdentity, "external.coverage.profile",
                      "profile version mismatch", true);
        }
        if (request.internal.day < coverage.fact.scope.first_day ||
            request.internal.day > coverage.fact.scope.last_day) {
            add_issue(coverage_domain, EvidenceError::WrongTradingDay, "external.coverage.day",
                      "internal trading day outside coverage", true);
        }
        if (coverage.fact.scope.contracts == ContractCoverage::ExplicitContracts) {
            for (const auto& contract : internal_contracts) {
                if (std::find(coverage.fact.scope.instruments.begin(),
                              coverage.fact.scope.instruments.end(),
                              contract) == coverage.fact.scope.instruments.end()) {
                    add_issue(coverage_domain, EvidenceError::NeedsReview,
                              "external.coverage.contract",
                              "internal contract outside coverage", false);
                }
            }
        }
    }
    for (const auto& issue : request.external.issues) {
        if (issue.error == EvidenceError::WrongIdentity ||
            issue.error == EvidenceError::Conflict ||
            issue.error == EvidenceError::InvalidInput ||
            issue.error == EvidenceError::TooLarge) {
            add_issue(coverage_domain, issue.error, "external.issue", issue.detail, true);
        }
    }
    finish(coverage_domain);

    // Orders.
    std::map<OrderId, const InternalOrderSnapshot*> local_orders;
    for (const auto& order : request.internal.orders) local_orders[order.id] = &order;
    std::map<OrderId, std::vector<const OrderObservationFact*>> external_orders;
    for (const auto& order : request.external.orders) {
        if (!order.local_order) {
            add_issue(orders, EvidenceError::NeedsReview, "order.unknown_external",
                      "external order has no local identity", false);
            continue;
        }
        external_orders[*order.local_order].push_back(&order);
        if (!local_orders.contains(*order.local_order)) {
            add_issue(orders, EvidenceError::NeedsReview, "order.unknown_local",
                      "external order local identity not in replay prefix", false);
        }
    }
    for (std::size_t left = 0; left < request.external.orders.size(); ++left) {
        for (std::size_t right = left + 1; right < request.external.orders.size(); ++right) {
            const auto& a = request.external.orders[left];
            const auto& b = request.external.orders[right];
            if (!a.external_order || !b.external_order || !a.local_order || !b.local_order) continue;
            if (*a.local_order == *b.local_order) continue;
            const auto relation = compare_external_aliases(
                *a.external_order, a.source_session, *b.external_order, b.source_session);
            if (relation == ExternalAliasMatch::Match) {
                add_issue(orders, EvidenceError::Conflict, "order.alias_global",
                          "same external alias maps to different local orders", true);
            }
        }
    }
    for (const auto& [id, order] : local_orders) {
        const auto found = external_orders.find(id);
        if (found == external_orders.end()) {
            add_issue(orders, EvidenceError::NeedsReview, "order.missing_external",
                      "local order has no external observation", false);
            continue;
        }
        if (found->second.size() > 1) {
            for (std::size_t left = 0; left < found->second.size(); ++left) {
                for (std::size_t right = left + 1; right < found->second.size(); ++right) {
                    const auto& a = *found->second[left];
                    const auto& b = *found->second[right];
                    if (a.external_order && b.external_order) {
                        const auto relation = compare_external_aliases(
                            *a.external_order, a.source_session, *b.external_order,
                            b.source_session);
                        if (relation == ExternalAliasMatch::Mismatch) {
                            add_issue(orders, EvidenceError::Conflict, "order.alias",
                                      "multiple external aliases for one local order", true);
                        }
                    }
                }
            }
        }
        for (std::size_t left = 0; left < found->second.size(); ++left) {
            for (std::size_t right = left + 1; right < found->second.size(); ++right) {
                const auto& a = *found->second[left];
                const auto& b = *found->second[right];
                if (a.status != b.status || a.cumulative_filled != b.cumulative_filled ||
                    a.remaining != b.remaining || a.cancel_state != b.cancel_state) {
                    add_issue(orders, EvidenceError::NeedsReview, "order.observation_conflict",
                              "multiple observations disagree", false);
                }
            }
        }
        const auto& external = *found->second.back();
        if (!same_account(external.account, order->intent.account) ||
            external.instrument != order->intent.instrument || external.day != order->intent.day) {
            add_issue(orders, EvidenceError::WrongIdentity, "order.scope",
                      "account/day/instrument mismatch", true);
        }
        add_identity_alias(orders, *order, external);
        if (external.status == ExternalOrderStatus::Unknown) {
            add_issue(orders, EvidenceError::NeedsReview, "order.status", "external status unknown", false);
        } else if (!status_matches(order->execution, external.status)) {
            add_issue(orders, EvidenceError::NeedsReview, "order.status",
                      "local/external status differ", terminal(order->execution) && terminal(
                          external.status == ExternalOrderStatus::Filled ? ExecutionState::Filled :
                          external.status == ExternalOrderStatus::Canceled ? ExecutionState::Canceled :
                          external.status == ExternalOrderStatus::Rejected ? ExecutionState::Rejected :
                          ExecutionState::Working));
        }
        if (external.original_quantity &&
            *external.original_quantity != order->intent.quantity) {
            add_issue(orders, EvidenceError::NeedsReview, "order.original_quantity",
                      "external original quantity differs", false);
        }
        if (external.cumulative_filled != order->booked) {
            add_issue(orders, EvidenceError::NeedsReview, "order.filled",
                      "cumulative filled differs from local booked", false);
        }
        Lots expected_remaining = order->intent.quantity - order->booked;
        if (expected_remaining < 0) expected_remaining = 0;
        if (external.remaining != expected_remaining) {
            add_issue(orders, EvidenceError::NeedsReview, "order.remaining",
                      "remaining quantity differs", false);
        }
        if (external.cancel_state != order->cancel) {
            add_issue(orders, EvidenceError::NeedsReview, "order.cancel",
                      "cancel state differs", false);
        }
    }
    finish(orders);

    // Trades.
    std::map<TradeKey, Trade> internal_trades;
    for (const auto& trade : request.internal.trades) internal_trades[trade.trade.key] = trade.trade;
    std::map<TradeKey, TradeObservationFact> external_trades;
    for (const auto& trade : request.external.trades) {
        const auto found = external_trades.find(trade.key);
        if (found != external_trades.end()) {
            const auto relation = compare_trade_observations(found->second, trade);
            if (relation == TradeObservationRelation::Conflicting) {
                add_issue(trades, EvidenceError::Conflict, "trade.conflict",
                          "same trade key with different economic content", true);
            }
            continue;
        }
        external_trades.emplace(trade.key, trade);
    }
    for (const auto& [key, external] : external_trades) {
        const auto local_trade_it = internal_trades.find(key);
        if (local_trade_it == internal_trades.end()) {
            add_issue(trades, EvidenceError::NeedsReview, "trade.external_only",
                      "external trade is not in replay prefix", false);
            continue;
        }
        if (!external.local_order) {
            add_issue(trades, EvidenceError::NeedsReview, "trade.unknown_local",
                      "external trade has no local order identity", false);
            continue;
        }
        const auto& local = local_trade_it->second;
        const InstrumentKey trade_contract{key.exchange, external.instrument};
        if (key.account != request.identity.account.account ||
            key.day != request.internal.day ||
            std::find(internal_contracts.begin(), internal_contracts.end(), trade_contract) ==
                internal_contracts.end()) {
            add_issue(trades, EvidenceError::WrongIdentity, "trade.scope",
                      "trade account/day/contract mismatch", true);
        }
        if (local.order != *external.local_order ||
            local.instrument != external.instrument || local.side != external.side ||
            local.offset != external.offset || local.quantity != external.quantity ||
            local.price != external.price) {
            add_issue(trades, EvidenceError::Conflict, "trade.economic",
                      "same trade key has different economic fields", true);
        }
    }
    for (const auto& [key, local] : internal_trades) {
        (void)local;
        if (!external_trades.contains(key)) {
            add_issue(trades, EvidenceError::NeedsReview, "trade.missing_external",
                      "internal trade has no external observation", false);
        }
    }
    finish(trades);

    // Positions.
    std::map<InstrumentKey, const InternalPositionSnapshot*> internal_positions;
    const auto add_internal_position = [&](const InternalPositionSnapshot& item) {
        const InstrumentKey key = (item.contract.exchange.empty() || item.contract.instrument.empty())
            ? request.internal.contract
            : item.contract;
        internal_positions[key] = &item;
    };
    if (!request.internal.positions.empty()) {
        for (const auto& item : request.internal.positions) add_internal_position(item);
    } else {
        add_internal_position(request.internal.position);
    }
    if (request.external.positions.empty()) {
        add_issue(positions, EvidenceError::NeedsReview, "position.missing",
                  "no external position observation", false);
    }
    std::map<InstrumentKey, const PositionObservationFact*> observed_positions;
    for (const auto& external : request.external.positions) {
        if (external.presence != ObservationPresence::Observed) {
            add_issue(positions, EvidenceError::NeedsReview, "position.presence",
                      "position was not observed", false);
            continue;
        }
        const auto internal_it = internal_positions.find(external.contract);
        if (internal_it == internal_positions.end()) {
            add_issue(positions, EvidenceError::NeedsReview, "position.extra_contract",
                      "external position contract not in internal scope", false);
            continue;
        }
        if (observed_positions.contains(external.contract)) {
            add_issue(positions, EvidenceError::Conflict, "position.duplicate",
                      "multiple external observations for one contract", true);
            continue;
        }
        observed_positions.emplace(external.contract, &external);
        const auto& position = *internal_it->second;
        if (external.account.account != position.anchor.account ||
            external.day != position.anchor.day) {
            add_issue(positions, EvidenceError::WrongIdentity, "position.scope",
                      "position account/day mismatch", true);
        }
        for (std::size_t index = 0; index < 4; ++index) {
            if (external.booked[index] != position.booked[index]) {
                add_issue(positions, EvidenceError::NeedsReview, "position.booked",
                          "booked bucket differs", false);
            }
            if (external.frozen[index] != position.frozen[index]) {
                add_issue(positions, EvidenceError::NeedsReview, "position.frozen",
                          "frozen bucket differs", false);
            }
            if (external.in_transit[index] != 0) {
                add_issue(positions, EvidenceError::NeedsReview, "position.in_transit",
                          "in-transit position remains", false);
            }
        }
    }
    for (const auto& [contract, internal_position] : internal_positions) {
        (void)internal_position;
        if (!observed_positions.contains(contract)) {
            add_issue(positions, EvidenceError::NeedsReview, "position.contract_missing",
                      "internal contract has no observed external position", false);
        }
    }
    finish(positions);

    // Funds.
    if (request.external.funds.empty()) {
        add_issue(funds, EvidenceError::NeedsReview, "funds.missing",
                  "no external funds observation", false);
    }
    std::size_t observed_funds = 0;
    for (const auto& external : request.external.funds) {
        if (external.presence != ObservationPresence::Observed) {
            add_issue(funds, EvidenceError::NeedsReview, "funds.presence",
                      "funds were not observed", false);
            continue;
        }
        ++observed_funds;
        if (external.account.account != request.identity.account.account ||
            external.day != request.internal.day) {
            add_issue(funds, EvidenceError::WrongIdentity, "funds.scope",
                      "funds account/day mismatch", true);
        }
        if (!external.has_balance || !external.has_available ||
            !external.has_margin || !external.has_frozen) {
            add_issue(funds, EvidenceError::MissingRequired, "funds.fields",
                      "external funds field missing", false);
            continue;
        }
        if (!request.internal.funds.balance || !request.internal.funds.available ||
            !request.internal.funds.margin || !request.internal.funds.frozen ||
            request.internal.funds.currency.empty() ||
            request.internal.funds.currency_scale > 6 ||
            request.internal.funds.funds_version == 0) {
            add_issue(funds, EvidenceError::MissingRequired, "funds.internal_fields",
                      "internal funds fields/version missing", false);
        } else {
            if (*request.internal.funds.balance != external.balance ||
                *request.internal.funds.available != external.available ||
                *request.internal.funds.margin != external.margin ||
                *request.internal.funds.frozen != external.frozen) {
                add_issue(funds, EvidenceError::Conflict, "funds.amounts",
                          "balance/available/margin/frozen differ", false);
            }
            if (request.internal.funds.currency != external.currency ||
                request.internal.funds.currency_scale != external.currency_scale) {
                add_issue(funds, EvidenceError::WrongIdentity, "funds.unit",
                          "currency/scale mismatch", true);
            }
            if (request.internal.funds.position_epoch != external.position_epoch) {
                add_issue(funds, EvidenceError::WrongIdentity, "funds.position_epoch",
                          "position epoch mismatch", true);
            }
            if (request.internal.funds.funds_version != external.observation_version) {
                add_issue(funds, EvidenceError::NeedsReview, "funds.version",
                          "funds observation version differs", false);
            }
        }
        if (!request.internal.funds.observation_present) {
            add_issue(funds, EvidenceError::NeedsReview, "funds.internal",
                      "internal snapshot has no funds observation", false);
        } else if (external.available != request.internal.funds.external_available ||
                   external.available != request.internal.funds.view.external_budget) {
            add_issue(funds, EvidenceError::NeedsReview, "funds.available",
                      "external available differs from internal external budget", false);
        }
        if (!request.internal.funds.view.has_external) {
            add_issue(funds, EvidenceError::NeedsReview, "funds.external_flag",
                      "internal funds view has no external coverage", false);
        }
        if (!request.internal.funds.view.local_ok || !request.internal.funds.view.external_ok ||
            request.internal.funds.view.uncovered != 0) {
            add_issue(funds, EvidenceError::NeedsReview, "funds.view",
                      "internal funds view is not sufficient", false);
        }
    }
    if (observed_funds == 0 && !request.external.funds.empty()) {
        add_issue(funds, EvidenceError::NeedsReview, "funds.observed",
                  "no observed external funds", false);
    }
    finish(funds);

    // Unknown sends.
    std::vector<UnknownSendFact> unknown_sends = request.unknown_sends;
    unknown_sends.insert(unknown_sends.end(), request.external.unknown_sends.begin(),
                         request.external.unknown_sends.end());
    for (const auto& unknown : unknown_sends) {
        if (unknown.run != request.identity.run ||
            unknown.journal != request.identity.journal ||
            (unknown.coverage &&
             (unknown.coverage->account != request.identity.account.account ||
              unknown.coverage->run != request.identity.run ||
              unknown.coverage->recovery_epoch != request.identity.recovery_epoch ||
              unknown.coverage->loss_generation != request.identity.loss_generation ||
              !(unknown.coverage->source_session == request.identity.external_session)))) {
            add_issue(unknown_domain, EvidenceError::WrongIdentity, "unknown_send.identity",
                      "unknown send identity/coverage mismatch", true);
        }
        const auto error = validate_unknown_send(unknown);
        if (error == EvidenceError::None || error == EvidenceError::NeedsReview) {
            add_issue(unknown_domain, EvidenceError::NeedsReview, "unknown_send",
                      "unknown send remains", false);
        } else {
            add_issue(unknown_domain, error, "unknown_send", "invalid unknown send", true);
        }
    }
    finish(unknown_domain);

    // Audit / generations.
    const auto audit_error = validate_audit_incomplete(request.audit);
    if (audit_error != EvidenceError::None) {
        add_issue(audit_domain, audit_error, "audit", "invalid audit fact", true);
    } else if (request.audit.active) {
        add_issue(audit_domain, EvidenceError::NeedsReview, "audit.active",
                  "AuditIncomplete is active", false);
    }
    const auto audit_loss = validate_audit_loss_relationship(request.audit);
    if (audit_loss == EvidenceError::NeedsReview) {
        add_issue(audit_domain, audit_loss, "audit.loss", "loss/audit relationship incomplete", false);
    } else if (audit_loss != EvidenceError::None) {
        add_issue(audit_domain, audit_loss, "audit.loss", "loss/audit relationship invalid", true);
    }
    if (request.audit.run != request.identity.run ||
        request.audit.journal != request.identity.journal ||
        !(request.audit.account == request.identity.account) ||
        request.audit.day != request.identity.day ||
        request.audit.recovery_epoch.value != request.identity.recovery_epoch.value ||
        request.audit.loss_generation.value != request.identity.loss_generation.value ||
        request.audit.latch_version.value != request.identity.latch_version.value) {
        add_issue(audit_domain, EvidenceError::WrongIdentity, "audit.identity",
                  "audit generation/identity mismatch", true);
    }
    if (request.internal.fault.loss_generation > request.identity.loss_generation.value ||
        request.internal.fault.latch_version > request.identity.latch_version.value) {
        add_issue(audit_domain, EvidenceError::EpochRegression, "audit.generation",
                  "internal loss/latch is ahead of identity", true);
    }
    finish(audit_domain);

    // Kill / latch.
    if (request.kill_active) {
        add_issue(kill_domain, EvidenceError::NeedsReview, "kill.active",
                  "Kill remains active", false);
    }
    if (request.latch_version.value != request.identity.latch_version.value) {
        add_issue(kill_domain, EvidenceError::WrongIdentity, "latch.version",
                  "latch version mismatch", true);
    }
    if (request.internal.fault.latch_version > request.identity.latch_version.value) {
        add_issue(kill_domain, EvidenceError::EpochRegression, "latch.internal",
                  "internal latch is ahead of identity", true);
    }
    finish(kill_domain);

    result.domains = {internal, identity_domain, coverage_domain, orders, trades, positions,
                      funds, unknown_domain, audit_domain, kill_domain};
    for (const auto& domain : result.domains) {
        result.issues.insert(result.issues.end(), domain.issues.begin(), domain.issues.end());
    }
    for (const auto& issue : result.issues) {
        if (issue.blocking) ++result.blocking_issue_count;
        else ++result.review_issue_count;
    }
    if (result.blocking_issue_count != 0) {
        result.status = ReconciliationStatus::Failed;
    } else if (result.review_issue_count != 0) {
        result.status = ReconciliationStatus::NeedsReview;
    } else {
        result.status = ReconciliationStatus::Reconciled;
    }
    result.production_trust_available = false;
    return result;
}

ReconciliationResult reconcile(const ReconciliationRequest& request) {
    try {
        return reconcile_impl(request);
    } catch (const std::bad_alloc&) {
        ReconciliationResult failed;
        failed.status = ReconciliationStatus::Failed;
        failed.blocking_issue_count = 1;
        return failed;
    } catch (...) {
        ReconciliationResult failed;
        failed.status = ReconciliationStatus::Failed;
        failed.blocking_issue_count = 1;
        return failed;
    }
}

} // namespace r3
} // namespace p03



