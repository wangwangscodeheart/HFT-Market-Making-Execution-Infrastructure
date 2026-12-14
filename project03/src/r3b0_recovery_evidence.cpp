#include "p03/r3b0_recovery_evidence.hpp"
#include <algorithm>
#include <limits>
#include <utility>

namespace p03 {
namespace r3b0 {
namespace {

constexpr Lots max_lots = max_input_lots;
constexpr Ticks max_ticks = max_input_ticks;
constexpr Money max_money_value = max_money;

bool text_ok(std::string_view value) noexcept {
    return !value.empty() && value.size() <= max_text_bytes;
}

bool optional_text_ok(const std::string& value) noexcept {
    return value.empty() || value.size() <= max_text_bytes;
}

bool origin_ok(EvidenceOrigin origin) noexcept {
    return origin == EvidenceOrigin::LocalFixture || origin == EvidenceOrigin::LocalSimulator ||
           origin == EvidenceOrigin::ExternalUnconfigured;
}

bool query_identity_ok(const QueryCoverageIdentity& identity) noexcept {
    return identity.valid();
}

bool external_order_text_ok(const ExternalOrderIdentity& identity) noexcept {
    return optional_text_ok(identity.exchange) && optional_text_ok(identity.order_system_id) &&
           optional_text_ok(identity.order_ref);
}

bool external_order_positive_ids(const ExternalOrderIdentity& identity) noexcept {
    if (identity.front_id && *identity.front_id <= 0) return false;
    if (identity.session_id && *identity.session_id <= 0) return false;
    return true;
}

bool checked_add_lots(Lots a, Lots b, Lots& out) noexcept {
    if ((b > 0 && a > std::numeric_limits<Lots>::max() - b) ||
        (b < 0 && a < std::numeric_limits<Lots>::min() - b)) {
        return false;
    }
    out = a + b;
    return true;
}

bool checked_add_money(Money a, Money b, Money& out) noexcept {
    if ((b > 0 && a > std::numeric_limits<Money>::max() - b) ||
        (b < 0 && a < std::numeric_limits<Money>::min() - b)) {
        return false;
    }
    out = a + b;
    return true;
}

bool valid_day(const TradingDay& day) noexcept { return day.valid(); }

bool valid_contract(const InstrumentKey& contract) noexcept {
    return text_ok(contract.exchange) && text_ok(contract.instrument);
}

bool valid_account(const ExternalAccountIdentity& account) noexcept {
    return text_ok(account.account) && text_ok(account.environment) && text_ok(account.broker);
}

bool valid_scope_contracts(const std::vector<InstrumentKey>& contracts) noexcept {
    if (contracts.size() > max_container_items) return false;
    for (const auto& contract : contracts) {
        if (!valid_contract(contract)) return false;
    }
    return true;
}

bool valid_item_list(const std::vector<std::string>& values) noexcept {
    if (values.size() > max_container_items) return false;
    for (const auto& value : values) {
        if (!text_ok(value)) return false;
    }
    return true;
}

bool valid_query_scope(const QueryCoverageScope& scope) noexcept {
    return scope.validate_shape() == Error::None && scope.instruments.size() <= max_container_items;
}

bool check_bounds(const std::array<Lots, 4>& values) noexcept {
    for (const auto value : values) {
        if (value < 0 || value > max_lots) return false;
    }
    return true;
}

bool check_bucket_sum(const std::array<Lots, 4>& booked,
                      const std::array<Lots, 4>& frozen,
                      const std::array<Lots, 4>& in_transit) noexcept {
    for (std::size_t index = 0; index < booked.size(); ++index) {
        Lots total{};
        if (!checked_add_lots(booked[index], frozen[index], total)) return false;
        if (!checked_add_lots(total, in_transit[index], total)) return false;
        if (total > max_lots) return false;
    }
    return true;
}

bool metadata_ok(const ObservationMetadata& metadata, bool require_time_window) noexcept {
    if (!optional_text_ok(metadata.source) || !optional_text_ok(metadata.profile) ||
        !optional_text_ok(metadata.scope) || !optional_text_ok(metadata.currency)) {
        return false;
    }
    if (require_time_window) {
        if (metadata.request_begin == 0 || metadata.response_end == 0 ||
            metadata.response_end < metadata.request_begin) {
            return false;
        }
    }
    return true;
}

void add_issue(CertificateCandidate& candidate, EvidenceError error, std::string field,
               std::string detail) {
    candidate.issues.push_back(CertificateValidationIssue{error, std::move(field), std::move(detail)});
}

bool has_issue(const CertificateCandidate& candidate, EvidenceError error) noexcept {
    return std::any_of(candidate.issues.begin(), candidate.issues.end(),
                       [error](const CertificateValidationIssue& issue) {
                           return issue.error == error;
                       });
}

} // namespace

std::string_view evidence_error_name(EvidenceError error) noexcept {
    switch (error) {
    case EvidenceError::None: return "None";
    case EvidenceError::InvalidInput: return "InvalidInput";
    case EvidenceError::MissingRequired: return "MissingRequired";
    case EvidenceError::WrongIdentity: return "WrongIdentity";
    case EvidenceError::WrongTradingDay: return "WrongTradingDay";
    case EvidenceError::CrossDayMix: return "CrossDayMix";
    case EvidenceError::UnsupportedVersion: return "UnsupportedVersion";
    case EvidenceError::EpochRegression: return "EpochRegression";
    case EvidenceError::UntrustedSource: return "UntrustedSource";
    case EvidenceError::OutOfRange: return "OutOfRange";
    case EvidenceError::Overflow: return "Overflow";
    case EvidenceError::TooLarge: return "TooLarge";
    case EvidenceError::Duplicate: return "Duplicate";
    case EvidenceError::Conflict: return "Conflict";
    case EvidenceError::Incomplete: return "Incomplete";
    case EvidenceError::QueryFailed: return "QueryFailed";
    case EvidenceError::CoverageUnknown: return "CoverageUnknown";
    case EvidenceError::NeedsReview: return "NeedsReview";
    case EvidenceError::NotQueried: return "NotQueried";
    case EvidenceError::OutOfOrder: return "OutOfOrder";
    case EvidenceError::NotAuthorized: return "NotAuthorized";
    case EvidenceError::InternalFailure: return "InternalFailure";
    }
    return "InvalidError";
}

std::string_view identity_provenance_name(IdentityProvenance provenance) noexcept {
    switch (provenance) {
    case IdentityProvenance::JournalSelfReported: return "JournalSelfReported";
    case IdentityProvenance::HarnessExpected: return "HarnessExpected";
    case IdentityProvenance::ExternalConfigUnverified: return "ExternalConfigUnverified";
    case IdentityProvenance::TrustedProduction: return "TrustedProduction";
    }
    return "InvalidProvenance";
}

EvidenceError validate_recovery_identity(const RecoveryIdentityFact& identity) noexcept {
    if (identity.schema_version != evidence_schema_version) return EvidenceError::UnsupportedVersion;
    if (identity.provenance == IdentityProvenance::TrustedProduction) {
        return EvidenceError::UntrustedSource;
    }
    if (!identity.journal.valid()) return EvidenceError::MissingRequired;
    if (!identity.run.valid()) return EvidenceError::MissingRequired;
    if (identity.instance == 0) return EvidenceError::MissingRequired;
    if (!valid_day(identity.day)) return EvidenceError::WrongTradingDay;
    if (!valid_contract(identity.contract)) return EvidenceError::MissingRequired;
    if (!text_ok(identity.config.config_id) || !text_ok(identity.config.profile_version)) {
        return EvidenceError::MissingRequired;
    }
    if (identity.recovery_epoch.value == 0) return EvidenceError::MissingRequired;
    if (!valid_account(identity.account)) return EvidenceError::MissingRequired;
    if (!identity.external_session.valid()) return EvidenceError::MissingRequired;
    return EvidenceError::None;
}

EvidenceError validate_identity_against_expected(
    const RecoveryIdentityFact& observed, const RecoveryIdentityFact& expected) noexcept {
    const auto observed_error = validate_recovery_identity(observed);
    if (observed_error != EvidenceError::None) return observed_error;
    const auto expected_error = validate_recovery_identity(expected);
    if (expected_error != EvidenceError::None) return expected_error;
    if (observed.provenance != IdentityProvenance::JournalSelfReported ||
        (expected.provenance != IdentityProvenance::HarnessExpected &&
         expected.provenance != IdentityProvenance::ExternalConfigUnverified)) {
        return EvidenceError::UntrustedSource;
    }
    if (observed.journal != expected.journal || observed.run != expected.run ||
        observed.instance != expected.instance || observed.contract != expected.contract ||
        observed.config != expected.config || !(observed.account == expected.account) ||
        !(observed.external_session == expected.external_session)) {
        return EvidenceError::WrongIdentity;
    }
    if (observed.day != expected.day) return EvidenceError::CrossDayMix;
    if (observed.recovery_epoch.value < expected.recovery_epoch.value ||
        observed.loss_generation.value < expected.loss_generation.value ||
        observed.latch_version.value < expected.latch_version.value) {
        return EvidenceError::EpochRegression;
    }
    if (observed.recovery_epoch.value != expected.recovery_epoch.value ||
        observed.loss_generation.value != expected.loss_generation.value ||
        observed.latch_version.value != expected.latch_version.value) {
        return EvidenceError::WrongIdentity;
    }
    return EvidenceError::None;
}

EvidenceError validate_identity_progress(
    const RecoveryIdentityFact& previous, const RecoveryIdentityFact& next) noexcept {
    const auto previous_error = validate_recovery_identity(previous);
    if (previous_error != EvidenceError::None) return previous_error;
    const auto next_error = validate_recovery_identity(next);
    if (next_error != EvidenceError::None) return next_error;
    if (previous.journal != next.journal || previous.run != next.run ||
        previous.instance != next.instance || previous.contract != next.contract ||
        previous.config != next.config || !(previous.account == next.account) ||
        !(previous.external_session == next.external_session)) {
        return EvidenceError::WrongIdentity;
    }
    if (previous.day != next.day) return EvidenceError::CrossDayMix;
    if (next.recovery_epoch.value < previous.recovery_epoch.value ||
        next.loss_generation.value < previous.loss_generation.value ||
        next.latch_version.value < previous.latch_version.value) {
        return EvidenceError::EpochRegression;
    }
    if (next.loss_generation.value > previous.loss_generation.value &&
        next.latch_version.value <= previous.latch_version.value) {
        return EvidenceError::NeedsReview;
    }
    return EvidenceError::None;
}

std::string_view query_coverage_assessment_name(QueryCoverageAssessment assessment) noexcept {
    switch (assessment) {
    case QueryCoverageAssessment::InvalidShape: return "InvalidShape";
    case QueryCoverageAssessment::QueryFailed: return "QueryFailed";
    case QueryCoverageAssessment::Incomplete: return "Incomplete";
    case QueryCoverageAssessment::CoverageUnknown: return "CoverageUnknown";
    case QueryCoverageAssessment::QueryCompleted: return "QueryCompleted";
    case QueryCoverageAssessment::NeedsReview: return "NeedsReview";
    }
    return "InvalidAssessment";
}

EvidenceError validate_query_coverage(const QueryCoverageObservation& observation) noexcept {
    if (observation.schema_version != evidence_schema_version) {
        return EvidenceError::UnsupportedVersion;
    }
    if (observation.fact.validate_shape() != Error::None) return EvidenceError::InvalidInput;
    if (!query_identity_ok(observation.fact.identity)) return EvidenceError::MissingRequired;
    if (!valid_query_scope(observation.fact.scope)) return EvidenceError::InvalidInput;
    if (!text_ok(observation.fact.profile_version)) return EvidenceError::MissingRequired;
    if (!metadata_ok(observation.metadata, true)) return EvidenceError::InvalidInput;
    if (!text_ok(observation.metadata.source) || !text_ok(observation.metadata.profile)) {
        return EvidenceError::MissingRequired;
    }
    if (observation.metadata.source != observation.fact.identity.source_session.source ||
        observation.metadata.profile != observation.fact.profile_version) {
        return EvidenceError::WrongIdentity;
    }
    if (!origin_ok(observation.origin)) return EvidenceError::MissingRequired;
    if (observation.observation_version == 0) return EvidenceError::MissingRequired;
    if (observation.absence_semantics_proven) return EvidenceError::NotAuthorized;
    if (observation.fact.end == QueryEndStatus::Failed) {
        return observation.query_error == Error::None ? EvidenceError::MissingRequired
                                                      : EvidenceError::None;
    }
    if (observation.query_error != Error::None) return EvidenceError::Conflict;
    return EvidenceError::None;
}

QueryCoverageAssessment assess_query_coverage(
    const QueryCoverageObservation& observation) noexcept {
    if (validate_query_coverage(observation) != EvidenceError::None) {
        return QueryCoverageAssessment::InvalidShape;
    }
    if (observation.fact.end == QueryEndStatus::Failed) {
        return QueryCoverageAssessment::QueryFailed;
    }
    if (observation.fact.end == QueryEndStatus::Incomplete) {
        return QueryCoverageAssessment::Incomplete;
    }
    if (observation.fact.expected_pages.has_value() &&
        observation.fact.received_pages != *observation.fact.expected_pages) {
        return QueryCoverageAssessment::Incomplete;
    }
    if (!observation.fact.missing_items.empty()) {
        return QueryCoverageAssessment::CoverageUnknown;
    }
    if (observation.fact.boundary == CoverageBoundaryMethod::Unknown) {
        return QueryCoverageAssessment::CoverageUnknown;
    }
    return QueryCoverageAssessment::QueryCompleted;
}

std::string_view coverage_boundary_relation_name(
    CoverageBoundaryRelation relation) noexcept {
    switch (relation) {
    case CoverageBoundaryRelation::CompatibleIdentityOnly: return "CompatibleIdentityOnly";
    case CoverageBoundaryRelation::WrongIdentity: return "WrongIdentity";
    case CoverageBoundaryRelation::WrongTradingDay: return "WrongTradingDay";
    case CoverageBoundaryRelation::WrongScope: return "WrongScope";
    case CoverageBoundaryRelation::BoundaryMethodMismatch: return "BoundaryMethodMismatch";
    case CoverageBoundaryRelation::Invalid: return "Invalid";
    }
    return "InvalidRelation";
}

CoverageBoundaryRelation compare_coverage_boundaries(
    const QueryCoverageObservation& left, const QueryCoverageObservation& right) noexcept {
    if (validate_query_coverage(left) != EvidenceError::None ||
        validate_query_coverage(right) != EvidenceError::None) {
        return CoverageBoundaryRelation::Invalid;
    }
    if (left.fact.identity.account != right.fact.identity.account ||
        left.fact.identity.run != right.fact.identity.run ||
        left.fact.identity.recovery_epoch != right.fact.identity.recovery_epoch ||
        left.fact.identity.loss_generation != right.fact.identity.loss_generation ||
        !(left.fact.identity.source_session == right.fact.identity.source_session) ||
        left.fact.profile_version != right.fact.profile_version) {
        return CoverageBoundaryRelation::WrongIdentity;
    }
    if (left.fact.scope.first_day != right.fact.scope.first_day ||
        left.fact.scope.last_day != right.fact.scope.last_day) {
        return CoverageBoundaryRelation::WrongTradingDay;
    }
    if (left.fact.scope.kind != right.fact.scope.kind ||
        left.fact.scope.contracts != right.fact.scope.contracts ||
        left.fact.scope.instruments != right.fact.scope.instruments ||
        left.fact.scope.orders != right.fact.scope.orders ||
        left.fact.scope.trade_identity_scope != right.fact.scope.trade_identity_scope) {
        return CoverageBoundaryRelation::WrongScope;
    }
    if (left.fact.boundary != right.fact.boundary) {
        return CoverageBoundaryRelation::BoundaryMethodMismatch;
    }
    return CoverageBoundaryRelation::CompatibleIdentityOnly;
}

EvidenceError validate_observation_scope_against_coverage(
    std::string_view account, TradingDay day, const InstrumentKey& contract,
    const QueryCoverageObservation& coverage) noexcept {
    const auto coverage_error = validate_query_coverage(coverage);
    if (coverage_error != EvidenceError::None) return coverage_error;
    if (!text_ok(account) || !valid_day(day) || !valid_contract(contract)) {
        return EvidenceError::MissingRequired;
    }
    if (coverage.fact.identity.account != account) return EvidenceError::WrongIdentity;
    if (day < coverage.fact.scope.first_day || day > coverage.fact.scope.last_day) {
        return EvidenceError::WrongTradingDay;
    }
    if (coverage.fact.scope.contracts == ContractCoverage::ExplicitContracts) {
        const auto found = std::find(coverage.fact.scope.instruments.begin(),
                                     coverage.fact.scope.instruments.end(), contract);
        if (found == coverage.fact.scope.instruments.end()) return EvidenceError::WrongIdentity;
    }
    return EvidenceError::None;
}

EvidenceError validate_observation_sequence(
    const std::vector<std::uint64_t>& sequences) noexcept {
    if (sequences.size() > max_container_items) return EvidenceError::TooLarge;
    if (sequences.empty()) return EvidenceError::NotQueried;
    for (std::size_t index = 1; index < sequences.size(); ++index) {
        if (sequences[index] == 0 || sequences[index - 1] == 0) {
            return EvidenceError::MissingRequired;
        }
        if (sequences[index] == sequences[index - 1]) return EvidenceError::Duplicate;
        if (sequences[index] < sequences[index - 1]) return EvidenceError::OutOfOrder;
    }
    return sequences.front() == 0 ? EvidenceError::MissingRequired : EvidenceError::None;
}

std::string_view external_order_status_name(ExternalOrderStatus status) noexcept {
    switch (status) {
    case ExternalOrderStatus::Unknown: return "Unknown";
    case ExternalOrderStatus::Working: return "Working";
    case ExternalOrderStatus::PartiallyFilled: return "PartiallyFilled";
    case ExternalOrderStatus::Filled: return "Filled";
    case ExternalOrderStatus::Canceled: return "Canceled";
    case ExternalOrderStatus::Rejected: return "Rejected";
    }
    return "InvalidStatus";
}

std::string_view order_identity_kind_name(OrderIdentityKind kind) noexcept {
    switch (kind) {
    case OrderIdentityKind::Complete: return "Complete";
    case OrderIdentityKind::RequestOnly: return "RequestOnly";
    case OrderIdentityKind::Unidentified: return "Unidentified";
    case OrderIdentityKind::LocalOnly: return "LocalOnly";
    case OrderIdentityKind::Invalid: return "Invalid";
    }
    return "InvalidKind";
}

EvidenceError validate_order_observation(const OrderObservationFact& observation) noexcept {
    if (observation.schema_version != evidence_schema_version) {
        return EvidenceError::UnsupportedVersion;
    }
    if (!text_ok(observation.account) || !text_ok(observation.instrument)) {
        return EvidenceError::MissingRequired;
    }
    if (!valid_day(observation.day)) return EvidenceError::WrongTradingDay;
    if (observation.status < ExternalOrderStatus::Unknown ||
        observation.status > ExternalOrderStatus::Rejected) {
        return EvidenceError::InvalidInput;
    }
    if (observation.cancel_state < CancelState::None ||
        observation.cancel_state > CancelState::Unknown) {
        return EvidenceError::InvalidInput;
    }
    if (observation.local_order && !observation.local_order->valid()) {
        return EvidenceError::InvalidInput;
    }
    if (observation.client_order && !observation.client_order->valid()) {
        return EvidenceError::InvalidInput;
    }
    if (observation.external_order &&
        (!external_order_text_ok(*observation.external_order) ||
         !external_order_positive_ids(*observation.external_order))) {
        return EvidenceError::InvalidInput;
    }
    if (!observation.local_order && !observation.external_order) {
        return EvidenceError::MissingRequired;
    }
    if (observation.cumulative_filled < 0 || observation.cumulative_filled > max_lots ||
        observation.remaining < 0 || observation.remaining > max_lots) {
        return EvidenceError::OutOfRange;
    }
    if (observation.original_quantity.has_value()) {
        if (*observation.original_quantity <= 0 || *observation.original_quantity > max_lots) {
            return EvidenceError::OutOfRange;
        }
        Lots total{};
        if (!checked_add_lots(observation.cumulative_filled, observation.remaining, total)) {
            return EvidenceError::Overflow;
        }
        if (total > *observation.original_quantity) return EvidenceError::Conflict;
    }
    if (!observation.source_session.valid()) return EvidenceError::MissingRequired;
    if (!origin_ok(observation.origin)) return EvidenceError::MissingRequired;
    if (observation.observation_sequence == 0 || observation.observation_version == 0 ||
        observation.observed_at == 0) {
        return EvidenceError::MissingRequired;
    }
    if (!metadata_ok(observation.metadata, true)) return EvidenceError::InvalidInput;
    if (observation.coverage) {
        if (!query_identity_ok(*observation.coverage)) return EvidenceError::InvalidInput;
        if (observation.coverage->account != observation.account) {
            return EvidenceError::WrongIdentity;
        }
    }
    return EvidenceError::None;
}

OrderIdentityKind classify_order_observation(
    const OrderObservationFact& observation) noexcept {
    if (validate_order_observation(observation) != EvidenceError::None) {
        return OrderIdentityKind::Invalid;
    }
    if (!observation.external_order) {
        return observation.local_order ? OrderIdentityKind::LocalOnly
                                       : OrderIdentityKind::Invalid;
    }
    const auto& external = *observation.external_order;
    const bool request_identity = text_ok(external.exchange) && text_ok(external.order_ref) &&
        external.front_id.has_value() && external.session_id.has_value();
    if (!request_identity) return OrderIdentityKind::Unidentified;
    if (text_ok(external.order_system_id)) return OrderIdentityKind::Complete;
    return OrderIdentityKind::RequestOnly;
}

ExternalAliasMatch compare_external_aliases(
    const ExternalOrderIdentity& left, const SourceSessionIdentity& left_session,
    const ExternalOrderIdentity& right, const SourceSessionIdentity& right_session) noexcept {
    if (!external_order_text_ok(left) || !external_order_text_ok(right) ||
        !external_order_positive_ids(left) || !external_order_positive_ids(right) ||
        !left_session.valid() || !right_session.valid()) {
        return ExternalAliasMatch::Invalid;
    }
    if (!text_ok(left.exchange) || !text_ok(left.order_ref) || !text_ok(left.order_system_id) ||
        !left.front_id || !left.session_id ||
        !text_ok(right.exchange) || !text_ok(right.order_ref) || !text_ok(right.order_system_id) ||
        !right.front_id || !right.session_id) {
        return ExternalAliasMatch::InsufficientIdentity;
    }
    if (left.exchange != right.exchange || left.order_ref != right.order_ref ||
        left.order_system_id != right.order_system_id || left.front_id != right.front_id ||
        left.session_id != right.session_id || !(left_session == right_session)) {
        return ExternalAliasMatch::Mismatch;
    }
    return ExternalAliasMatch::Match;
}

std::string_view trade_observation_relation_name(
    TradeObservationRelation relation) noexcept {
    switch (relation) {
    case TradeObservationRelation::Distinct: return "Distinct";
    case TradeObservationRelation::Identical: return "Identical";
    case TradeObservationRelation::Conflicting: return "Conflicting";
    case TradeObservationRelation::Invalid: return "Invalid";
    }
    return "InvalidRelation";
}

EvidenceError validate_trade_observation(const TradeObservationFact& observation) noexcept {
    if (observation.schema_version != evidence_schema_version) {
        return EvidenceError::UnsupportedVersion;
    }
    if (!text_ok(observation.key.account) || !valid_day(observation.key.day) ||
        !text_ok(observation.key.exchange) || !text_ok(observation.key.scope) ||
        !text_ok(observation.key.trade_id) || !text_ok(observation.instrument)) {
        return EvidenceError::MissingRequired;
    }
    if (observation.local_order && !observation.local_order->valid()) {
        return EvidenceError::InvalidInput;
    }
    if (observation.external_order &&
        (!external_order_text_ok(*observation.external_order) ||
         !external_order_positive_ids(*observation.external_order))) {
        return EvidenceError::InvalidInput;
    }
    if (observation.side != Side::Buy && observation.side != Side::Sell) {
        return EvidenceError::InvalidInput;
    }
    if (observation.offset < Offset::Open || observation.offset > Offset::CloseYesterday) {
        return EvidenceError::InvalidInput;
    }
    if (observation.quantity <= 0 || observation.quantity > max_lots ||
        observation.price <= 0 || observation.price > max_ticks) {
        return EvidenceError::OutOfRange;
    }
    if (!observation.source_session.valid()) return EvidenceError::MissingRequired;
    if (!origin_ok(observation.origin)) return EvidenceError::MissingRequired;
    if (observation.observation_sequence == 0 || observation.observation_version == 0 ||
        observation.observed_at == 0) {
        return EvidenceError::MissingRequired;
    }
    if (!metadata_ok(observation.metadata, true)) return EvidenceError::InvalidInput;
    if (observation.coverage) {
        if (!query_identity_ok(*observation.coverage)) return EvidenceError::InvalidInput;
        if (observation.coverage->account != observation.key.account) {
            return EvidenceError::WrongIdentity;
        }
    }
    return EvidenceError::None;
}

TradeObservationRelation compare_trade_observations(
    const TradeObservationFact& left, const TradeObservationFact& right) noexcept {
    if (validate_trade_observation(left) != EvidenceError::None ||
        validate_trade_observation(right) != EvidenceError::None) {
        return TradeObservationRelation::Invalid;
    }
    if (left.key != right.key) return TradeObservationRelation::Distinct;
    if (left.local_order == right.local_order && left.instrument == right.instrument &&
        left.side == right.side && left.offset == right.offset &&
        left.quantity == right.quantity && left.price == right.price) {
        return TradeObservationRelation::Identical;
    }
    return TradeObservationRelation::Conflicting;
}

std::string_view observation_presence_name(ObservationPresence presence) noexcept {
    switch (presence) {
    case ObservationPresence::NotQueried: return "NotQueried";
    case ObservationPresence::QueryFailed: return "QueryFailed";
    case ObservationPresence::Observed: return "Observed";
    }
    return "InvalidPresence";
}

EvidenceError validate_position_observation(
    const PositionObservationFact& observation) noexcept {
    if (observation.schema_version != evidence_schema_version) {
        return EvidenceError::UnsupportedVersion;
    }
    if (observation.presence < ObservationPresence::NotQueried ||
        observation.presence > ObservationPresence::Observed) {
        return EvidenceError::InvalidInput;
    }
    if (observation.presence == ObservationPresence::NotQueried) {
        return observation.query_error == Error::None ? EvidenceError::None
                                                      : EvidenceError::InvalidInput;
    }
    if (!valid_account(observation.account) || !valid_day(observation.day) ||
        !valid_contract(observation.contract)) {
        return EvidenceError::MissingRequired;
    }
    if (!observation.source_session.valid()) return EvidenceError::MissingRequired;
    if (!check_bounds(observation.booked) || !check_bounds(observation.frozen) ||
        !check_bounds(observation.in_transit)) {
        return EvidenceError::OutOfRange;
    }
    if (observation.coverage && !query_identity_ok(*observation.coverage)) {
        return EvidenceError::InvalidInput;
    }
    if (observation.presence == ObservationPresence::QueryFailed) {
        if (observation.query_error == Error::None) return EvidenceError::MissingRequired;
        for (const auto value : observation.booked) if (value != 0) return EvidenceError::Conflict;
        for (const auto value : observation.frozen) if (value != 0) return EvidenceError::Conflict;
        for (const auto value : observation.in_transit) if (value != 0) return EvidenceError::Conflict;
        return EvidenceError::None;
    }
    if (!origin_ok(observation.origin)) return EvidenceError::MissingRequired;
    if (!observation.coverage) return EvidenceError::MissingRequired;
    if (observation.coverage->account != observation.account.account) {
        return EvidenceError::WrongIdentity;
    }
    if (observation.observation_sequence == 0 || observation.observation_version == 0 ||
        observation.observed_at == 0) {
        return EvidenceError::MissingRequired;
    }
    if (!metadata_ok(observation.metadata, true)) return EvidenceError::InvalidInput;
    if (!check_bucket_sum(observation.booked, observation.frozen, observation.in_transit)) {
        return EvidenceError::Overflow;
    }
    return EvidenceError::None;
}

EvidenceError validate_funds_observation(
    const FundsObservationFact& observation) noexcept {
    if (observation.schema_version != evidence_schema_version) {
        return EvidenceError::UnsupportedVersion;
    }
    if (observation.presence < ObservationPresence::NotQueried ||
        observation.presence > ObservationPresence::Observed) {
        return EvidenceError::InvalidInput;
    }
    if (observation.presence == ObservationPresence::NotQueried) {
        return observation.query_error == Error::None ? EvidenceError::None
                                                      : EvidenceError::InvalidInput;
    }
    if (!valid_account(observation.account) || !valid_day(observation.day) ||
        !text_ok(observation.currency) || observation.position_epoch == 0) {
        return EvidenceError::MissingRequired;
    }
    if (observation.currency_scale > 6) return EvidenceError::InvalidInput;
    if (!observation.source_session.valid()) return EvidenceError::MissingRequired;
    if (observation.balance < 0 || observation.balance > max_money_value ||
        observation.available < 0 || observation.available > max_money_value ||
        observation.margin < 0 || observation.margin > max_money_value ||
        observation.frozen < 0 || observation.frozen > max_money_value) {
        return EvidenceError::OutOfRange;
    }
    if (observation.coverage && !query_identity_ok(*observation.coverage)) {
        return EvidenceError::InvalidInput;
    }
    if (observation.presence == ObservationPresence::QueryFailed) {
        if (observation.query_error == Error::None) return EvidenceError::MissingRequired;
        if (observation.balance != 0 || observation.available != 0 ||
            observation.margin != 0 || observation.frozen != 0) {
            return EvidenceError::Conflict;
        }
        return EvidenceError::None;
    }
    if (!observation.has_balance || !observation.has_available ||
        !observation.has_margin || !observation.has_frozen) {
        return EvidenceError::MissingRequired;
    }
    if (!origin_ok(observation.origin)) return EvidenceError::MissingRequired;
    if (!observation.coverage) return EvidenceError::MissingRequired;
    if (observation.coverage->account != observation.account.account) {
        return EvidenceError::WrongIdentity;
    }
    if (observation.observation_sequence == 0 || observation.observation_version == 0 ||
        observation.observed_at == 0) {
        return EvidenceError::MissingRequired;
    }
    if (!metadata_ok(observation.metadata, true)) return EvidenceError::InvalidInput;
    if (observation.available > observation.balance || observation.margin > observation.balance ||
        observation.frozen > observation.balance) {
        return EvidenceError::NeedsReview;
    }
    Money committed{};
    if (!checked_add_money(observation.margin, observation.frozen, committed)) {
        return EvidenceError::Overflow;
    }
    if (committed > observation.balance) return EvidenceError::NeedsReview;
    return EvidenceError::None;
}

EvidenceError validate_position_funds_scope(
    const PositionObservationFact& position, const FundsObservationFact& funds,
    std::string_view expected_account, TradingDay expected_day) noexcept {
    const auto position_error = validate_position_observation(position);
    if (position_error != EvidenceError::None) return position_error;
    const auto funds_error = validate_funds_observation(funds);
    if (funds_error != EvidenceError::None) return funds_error;
    if (position.presence != ObservationPresence::Observed) {
        return position.presence == ObservationPresence::QueryFailed ? EvidenceError::QueryFailed
                                                                     : EvidenceError::NotQueried;
    }
    if (funds.presence != ObservationPresence::Observed) {
        return funds.presence == ObservationPresence::QueryFailed ? EvidenceError::QueryFailed
                                                                  : EvidenceError::NotQueried;
    }
    if (expected_account.empty() || !expected_day.valid()) return EvidenceError::MissingRequired;
    if (!(position.account == funds.account)) return EvidenceError::WrongIdentity;
    if (position.day != funds.day) return EvidenceError::WrongTradingDay;
    if (position.account.account != expected_account) return EvidenceError::WrongIdentity;
    if (position.day != expected_day) return EvidenceError::WrongTradingDay;
    if (position.coverage && funds.coverage &&
        !(position.coverage->source_session == funds.coverage->source_session)) {
        return EvidenceError::WrongIdentity;
    }
    return EvidenceError::None;
}

EvidenceError validate_unknown_send(const UnknownSendFact& fact) noexcept {
    if (fact.schema_version != evidence_schema_version) {
        return EvidenceError::UnsupportedVersion;
    }
    if ((fact.kind != UnknownSendKind::NewOrder && fact.kind != UnknownSendKind::Cancel) ||
        (fact.state < UnknownSendState::Open || fact.state > UnknownSendState::Failed)) {
        return EvidenceError::InvalidInput;
    }
    if (!fact.order.valid() || !fact.command.valid() || !fact.reservation.valid() ||
        !fact.run.valid() || !fact.journal.valid()) {
        return EvidenceError::MissingRequired;
    }
    if (fact.journal_prefix_confirmed && fact.acknowledged_prefix.value == 0) {
        return EvidenceError::MissingRequired;
    }
    if (fact.kind == UnknownSendKind::Cancel) {
        if (!fact.cancel || !fact.cancel->valid()) return EvidenceError::MissingRequired;
    }
    if (fact.coverage && !query_identity_ok(*fact.coverage)) return EvidenceError::InvalidInput;
    if (fact.external_order &&
        (!external_order_text_ok(*fact.external_order) ||
         !external_order_positive_ids(*fact.external_order))) {
        return EvidenceError::InvalidInput;
    }
    if (fact.state == UnknownSendState::ResolvedPresent) {
        if (fact.external_exists != true) return EvidenceError::Conflict;
        if (!fact.external_order) return EvidenceError::NeedsReview;
        // R3-B0 can represent the observation but cannot certify resolution.
        return EvidenceError::NeedsReview;
    }
    if (fact.state == UnknownSendState::ResolvedAbsent) {
        if (fact.external_exists != false) return EvidenceError::Conflict;
        if (!fact.coverage || fact.query_error != Error::None) {
            return EvidenceError::NeedsReview;
        }
        // R3-B0 cannot prove absence without a trusted coverage protocol.
        return EvidenceError::NeedsReview;
    }
    if (fact.state == UnknownSendState::Open && !fact.manual_review_required) {
        return EvidenceError::NeedsReview;
    }
    if (fact.state == UnknownSendState::Failed && !fact.manual_review_required) {
        return EvidenceError::NeedsReview;
    }
    if (fact.first_unknown_at == 0 || fact.observation_version == 0) {
        return EvidenceError::MissingRequired;
    }
    return EvidenceError::None;
}

std::string_view audit_incomplete_kind_name(AuditIncompleteKind kind) noexcept {
    switch (kind) {
    case AuditIncompleteKind::CallbackLoss: return "CallbackLoss";
    case AuditIncompleteKind::JournalFailure: return "JournalFailure";
    case AuditIncompleteKind::UnknownSend: return "UnknownSend";
    case AuditIncompleteKind::ExternalCoverageGap: return "ExternalCoverageGap";
    case AuditIncompleteKind::Manual: return "Manual";
    }
    return "InvalidKind";
}

EvidenceError validate_audit_incomplete(const AuditIncompleteFact& fact) noexcept {
    if (fact.schema_version != evidence_schema_version) {
        return EvidenceError::UnsupportedVersion;
    }
    if (fact.kind < AuditIncompleteKind::CallbackLoss ||
        fact.kind > AuditIncompleteKind::Manual) {
        return EvidenceError::InvalidInput;
    }
    if (!fact.run.valid() || !fact.journal.valid() || !valid_account(fact.account) ||
        !valid_day(fact.day) || !valid_scope_contracts(fact.contracts)) {
        return EvidenceError::MissingRequired;
    }
    if (!valid_item_list(fact.related_unknown_send_ids) ||
        !valid_item_list(fact.evidence_refs)) {
        return EvidenceError::TooLarge;
    }
    if (!fact.active) {
        if (fact.resolved) {
            if (fact.evidence_refs.empty() || fact.resolved_through == 0) {
                return EvidenceError::MissingRequired;
            }
        }
        return EvidenceError::None;
    }
    if (fact.resolved) return EvidenceError::Conflict;
    if (fact.recovery_epoch.value == 0 || fact.latch_version.value == 0) {
        return EvidenceError::MissingRequired;
    }
    if (!fact.source_session.valid() || fact.first_observed_at == 0 ||
        fact.last_observed_at < fact.first_observed_at) {
        return EvidenceError::MissingRequired;
    }
    if (fact.range_known) {
        if (fact.first_missing_ingress_sequence == 0 ||
            fact.last_missing_ingress_sequence < fact.first_missing_ingress_sequence ||
            fact.missing_count == 0) {
            return EvidenceError::InvalidInput;
        }
    }
    if (fact.kind == AuditIncompleteKind::CallbackLoss) {
        if (fact.loss_generation.value == 0 || fact.missing_count == 0 ||
            fact.related_unknown_send_ids.empty()) {
            return EvidenceError::MissingRequired;
        }
    }
    if (fact.kind == AuditIncompleteKind::UnknownSend &&
        fact.related_unknown_send_ids.empty()) {
        return EvidenceError::MissingRequired;
    }
    if ((fact.kind == AuditIncompleteKind::ExternalCoverageGap ||
         fact.kind == AuditIncompleteKind::Manual) &&
        fact.evidence_refs.empty()) {
        return EvidenceError::MissingRequired;
    }
    return EvidenceError::None;
}

EvidenceError validate_audit_transition(
    const AuditIncompleteFact& previous, const AuditIncompleteFact& next,
    const AuditResolutionEvidence& resolution) noexcept {
    const auto previous_error = validate_audit_incomplete(previous);
    if (previous_error != EvidenceError::None) return previous_error;
    const auto next_error = validate_audit_incomplete(next);
    if (next_error != EvidenceError::None) return next_error;
    if (previous.run != next.run || previous.journal != next.journal ||
        !(previous.account == next.account)) {
        return EvidenceError::WrongIdentity;
    }
    if (previous.day != next.day) return EvidenceError::CrossDayMix;
    if (previous.resolved && !next.resolved) return EvidenceError::Conflict;
    if (next.recovery_epoch.value < previous.recovery_epoch.value ||
        next.loss_generation.value < previous.loss_generation.value ||
        next.latch_version.value < previous.latch_version.value) {
        return EvidenceError::EpochRegression;
    }
    if (next.loss_generation.value > previous.loss_generation.value &&
        next.latch_version.value <= previous.latch_version.value) {
        return EvidenceError::NeedsReview;
    }
    if (previous.active && !next.active) {
        if (resolution.coverage_refs.empty() || resolution.certificate_candidate_refs.empty() ||
            resolution.resolved_through == 0 || !next.resolved ||
            next.resolved_through != resolution.resolved_through) {
            return EvidenceError::MissingRequired;
        }
        if (!valid_item_list(resolution.coverage_refs) ||
            !valid_item_list(resolution.certificate_candidate_refs)) {
            return EvidenceError::TooLarge;
        }
    }
    return EvidenceError::None;
}

EvidenceError validate_audit_loss_relationship(
    const AuditIncompleteFact& fact) noexcept {
    const auto error = validate_audit_incomplete(fact);
    if (error != EvidenceError::None) return error;
    if (fact.active && fact.latch_version.value == 0) return EvidenceError::MissingRequired;
    if (fact.active && fact.kind == AuditIncompleteKind::CallbackLoss &&
        fact.loss_generation.value == 0) {
        return EvidenceError::MissingRequired;
    }
    if (fact.loss_generation.value > 0 && !fact.active && !fact.resolved) {
        return EvidenceError::NeedsReview;
    }
    if (fact.loss_generation.value > 0 && fact.latch_version.value == 0) {
        return EvidenceError::MissingRequired;
    }
    return EvidenceError::None;
}

std::string_view certificate_candidate_status_name(
    CertificateCandidateStatus status) noexcept {
    switch (status) {
    case CertificateCandidateStatus::NotIssuable: return "NotIssuable";
    case CertificateCandidateStatus::Incomplete: return "Incomplete";
    case CertificateCandidateStatus::NeedsReview: return "NeedsReview";
    case CertificateCandidateStatus::Failed: return "Failed";
    }
    return "InvalidStatus";
}

CertificateCandidate evaluate_certificate_candidate(
    const CertificateEvidenceSet& evidence) {
    CertificateCandidate candidate;
    candidate.candidate_id = evidence.candidate_id;
    candidate.candidate_version = evidence.candidate_version;
    const auto oversized = evidence.coverage.size() > max_container_items ||
        evidence.orders.size() > max_container_items ||
        evidence.trades.size() > max_container_items ||
        evidence.positions.size() > max_container_items ||
        evidence.funds.size() > max_container_items ||
        evidence.unknown_sends.size() > max_container_items ||
        evidence.audit.contracts.size() > max_container_items ||
        evidence.raw_evidence_refs.size() > max_container_items;
    if (oversized) {
        add_issue(candidate, EvidenceError::TooLarge, "evidence", "container exceeds bound");
        candidate.status = CertificateCandidateStatus::Failed;
        return candidate;
    }
    if (!valid_item_list(evidence.raw_evidence_refs)) {
        add_issue(candidate, EvidenceError::TooLarge, "raw_evidence_refs", "invalid or too large");
        candidate.status = CertificateCandidateStatus::Failed;
        return candidate;
    }
    candidate.evidence = evidence;
    if (evidence.schema_version != evidence_schema_version) {
        add_issue(candidate, EvidenceError::UnsupportedVersion, "schema_version", "unsupported");
        candidate.status = CertificateCandidateStatus::Failed;
        return candidate;
    }
    if (!text_ok(evidence.candidate_id) || !text_ok(evidence.candidate_version) ||
        !text_ok(evidence.profile_version)) {
        add_issue(candidate, EvidenceError::MissingRequired, "candidate_identity", "missing");
        candidate.status = CertificateCandidateStatus::Incomplete;
    }
    const auto identity_error = validate_recovery_identity(evidence.identity);
    if (identity_error != EvidenceError::None) {
        add_issue(candidate, identity_error, "identity", "invalid");
        candidate.status = CertificateCandidateStatus::Failed;
    }
    if (evidence.replay.journal != evidence.identity.journal) {
        add_issue(candidate, EvidenceError::WrongIdentity, "replay.journal", "mismatch");
        candidate.status = CertificateCandidateStatus::NeedsReview;
    }
    if (evidence.replay.status != ReplayStatus::Complete) {
        add_issue(candidate, EvidenceError::Incomplete, "replay.status", "not complete");
        if (candidate.status != CertificateCandidateStatus::Failed) {
            candidate.status = CertificateCandidateStatus::Incomplete;
        }
    }
    if (evidence.coverage.empty()) {
        add_issue(candidate, EvidenceError::Incomplete, "coverage", "empty");
        if (candidate.status != CertificateCandidateStatus::Failed) {
            candidate.status = CertificateCandidateStatus::Incomplete;
        }
    }
    for (const auto& coverage : evidence.coverage) {
        const auto coverage_error = validate_query_coverage(coverage);
        if (coverage_error != EvidenceError::None) {
            add_issue(candidate, coverage_error, "coverage", "invalid");
            candidate.status = CertificateCandidateStatus::Failed;
            continue;
        }
        const auto assessment = assess_query_coverage(coverage);
        if (assessment != QueryCoverageAssessment::QueryCompleted) {
            add_issue(candidate, EvidenceError::NeedsReview, "coverage.assessment",
                      std::string(query_coverage_assessment_name(assessment)));
            if (candidate.status != CertificateCandidateStatus::Failed) {
                candidate.status = CertificateCandidateStatus::NeedsReview;
            }
        }
    }
    for (const auto& order : evidence.orders) {
        const auto error = validate_order_observation(order);
        if (error != EvidenceError::None) {
            add_issue(candidate, error, "order", "invalid");
            candidate.status = CertificateCandidateStatus::Failed;
        }
    }
    for (const auto& trade : evidence.trades) {
        const auto error = validate_trade_observation(trade);
        if (error != EvidenceError::None) {
            add_issue(candidate, error, "trade", "invalid");
            candidate.status = CertificateCandidateStatus::Failed;
        }
    }
    for (const auto& position : evidence.positions) {
        const auto error = validate_position_observation(position);
        if (error != EvidenceError::None) {
            add_issue(candidate, error, "position", "invalid");
            candidate.status = CertificateCandidateStatus::Failed;
        }
    }
    for (const auto& funds : evidence.funds) {
        const auto error = validate_funds_observation(funds);
        if (error != EvidenceError::None) {
            add_issue(candidate, error, "funds", "invalid");
            candidate.status = CertificateCandidateStatus::Failed;
        }
    }
    for (const auto& unknown : evidence.unknown_sends) {
        const auto error = validate_unknown_send(unknown);
        if (error == EvidenceError::None || error == EvidenceError::NeedsReview) {
            add_issue(candidate, EvidenceError::NeedsReview, "unknown_send", "unresolved");
            if (candidate.status != CertificateCandidateStatus::Failed) {
                candidate.status = CertificateCandidateStatus::NeedsReview;
            }
        } else {
            add_issue(candidate, error, "unknown_send", "invalid");
            candidate.status = CertificateCandidateStatus::Failed;
        }
    }
    const auto audit_error = validate_audit_incomplete(evidence.audit);
    if (audit_error != EvidenceError::None) {
        add_issue(candidate, audit_error, "audit", "invalid");
        candidate.status = CertificateCandidateStatus::Failed;
    } else if (evidence.audit.active) {
        add_issue(candidate, EvidenceError::NeedsReview, "audit", "active");
        if (candidate.status != CertificateCandidateStatus::Failed) {
            candidate.status = CertificateCandidateStatus::NeedsReview;
        }
    }
    if (evidence.identity.loss_generation.value != evidence.audit.loss_generation.value ||
        evidence.identity.latch_version.value != evidence.audit.latch_version.value ||
        evidence.identity.recovery_epoch.value != evidence.audit.recovery_epoch.value) {
        add_issue(candidate, EvidenceError::EpochRegression, "audit.generation", "mismatch");
        candidate.status = CertificateCandidateStatus::Failed;
    }
    // R3-B0 has no trusted production identity source. Even a fully formed
    // candidate remains non-issuable and cannot grant Ready/Dispatch.
    add_issue(candidate, EvidenceError::UntrustedSource, "identity.provenance",
              "production trusted identity unavailable");
    if (candidate.status == CertificateCandidateStatus::NotIssuable) {
        candidate.status = CertificateCandidateStatus::NotIssuable;
    }
    return candidate;
}

} // namespace r3b0
} // namespace p03

