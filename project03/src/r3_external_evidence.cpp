#include "p03/r3_external_evidence.hpp"
#include <algorithm>
#include <array>
#include <fstream>
#include <limits>
#include <map>
#include <set>
#include <sstream>
#include <utility>

namespace p03 {
namespace r3 {
using namespace r3b0;
namespace {

constexpr std::size_t max_identity_file_bytes = 64 * 1024;
constexpr std::size_t max_identity_lines = 128;
constexpr std::size_t max_identity_text = 256;
constexpr std::size_t max_source_contracts = 256;

bool text_ok(std::string_view value) noexcept {
    return !value.empty() && value.size() <= max_identity_text;
}

bool parse_u64(const std::string& text, std::uint64_t& out) noexcept {
    if (text.empty() || text.front() == '-') return false;
    try {
        std::size_t consumed{};
        const auto value = std::stoull(text, &consumed, 0);
        if (consumed != text.size()) return false;
        out = value;
        return true;
    } catch (...) {
        return false;
    }
}

std::string trim(std::string value) {
    const auto is_space = [](unsigned char ch) { return ch == ' ' || ch == '\t' || ch == '\r'; };
    while (!value.empty() && is_space(static_cast<unsigned char>(value.front()))) value.erase(value.begin());
    while (!value.empty() && is_space(static_cast<unsigned char>(value.back()))) value.pop_back();
    return value;
}

bool parse_contracts(const std::string& text, std::vector<InstrumentKey>& contracts) {
    contracts.clear();
    std::size_t start = 0;
    while (start <= text.size()) {
        const auto end = text.find_first_of(";,", start);
        const auto item = trim(text.substr(start, end == std::string::npos ? std::string::npos : end - start));
        if (!item.empty()) {
            const auto colon = item.find(':');
            if (colon == std::string::npos || colon == 0 || colon + 1 >= item.size()) return false;
            InstrumentKey contract{item.substr(0, colon), item.substr(colon + 1)};
            if (!text_ok(contract.exchange) || !text_ok(contract.instrument)) return false;
            contracts.push_back(std::move(contract));
        }
        if (end == std::string::npos) break;
        start = end + 1;
        if (contracts.size() > max_source_contracts) return false;
    }
    if (contracts.empty() || contracts.size() > max_source_contracts) return false;
    std::sort(contracts.begin(), contracts.end());
    contracts.erase(std::unique(contracts.begin(), contracts.end()), contracts.end());
    return true;
}

std::string normalized_absolute(const std::filesystem::path& path) {
    std::error_code error;
    auto absolute = std::filesystem::absolute(path, error);
    if (error) return path.lexically_normal().string();
    auto canonical = std::filesystem::weakly_canonical(absolute, error);
    if (!error) return canonical.string();
    return absolute.lexically_normal().string();
}

void add_issue(IdentitySourceAssessment& assessment, IdentitySourceIssue issue) {
    if (issue != IdentitySourceIssue::None) assessment.issues.push_back(issue);
}

} // namespace

std::string_view identity_source_kind_name(IdentitySourceKind kind) noexcept {
    switch (kind) {
    case IdentitySourceKind::JournalSelfReported: return "JournalSelfReported";
    case IdentitySourceKind::HarnessExpected: return "HarnessExpected";
    case IdentitySourceKind::SyntheticFake: return "SyntheticFake";
    case IdentitySourceKind::ExternalConfigFile: return "ExternalConfigFile";
    case IdentitySourceKind::TrustedAttested: return "TrustedAttested";
    }
    return "InvalidSourceKind";
}

std::string_view identity_source_issue_name(IdentitySourceIssue issue) noexcept {
    switch (issue) {
    case IdentitySourceIssue::None: return "None";
    case IdentitySourceIssue::FileMissing: return "FileMissing";
    case IdentitySourceIssue::FileTooLarge: return "FileTooLarge";
    case IdentitySourceIssue::MissingField: return "MissingField";
    case IdentitySourceIssue::InvalidField: return "InvalidField";
    case IdentitySourceIssue::UnsupportedVersion: return "UnsupportedVersion";
    case IdentitySourceIssue::ProductionTrustClaimRejected: return "ProductionTrustClaimRejected";
    case IdentitySourceIssue::SourceIsolationViolation: return "SourceIsolationViolation";
    case IdentitySourceIssue::IdentityMismatch: return "IdentityMismatch";
    case IdentitySourceIssue::GenerationMismatch: return "GenerationMismatch";
    case IdentitySourceIssue::ProductionTrustUnavailable: return "ProductionTrustUnavailable";
    }
    return "InvalidIssue";
}

bool identity_source_isolation_ok(
    const std::filesystem::path& source_path,
    const std::filesystem::path& journal_path) {
    return normalized_absolute(source_path) != normalized_absolute(journal_path);
}

IdentitySourceAssessment load_expected_identity_file(
    const std::filesystem::path& source_path,
    const std::filesystem::path& journal_path) {
    IdentitySourceAssessment assessment;
    assessment.source_kind = IdentitySourceKind::ExternalConfigFile;
    assessment.production_trust_available = false;
    assessment.source_isolated = identity_source_isolation_ok(source_path, journal_path);
    if (!assessment.source_isolated) {
        add_issue(assessment, IdentitySourceIssue::SourceIsolationViolation);
        return assessment;
    }
    std::error_code error;
    const auto size = std::filesystem::file_size(source_path, error);
    if (error) {
        add_issue(assessment, IdentitySourceIssue::FileMissing);
        return assessment;
    }
    if (size > max_identity_file_bytes) {
        add_issue(assessment, IdentitySourceIssue::FileTooLarge);
        return assessment;
    }
    std::ifstream input(source_path, std::ios::binary);
    if (!input) {
        add_issue(assessment, IdentitySourceIssue::FileMissing);
        return assessment;
    }
    std::map<std::string, std::string> values;
    std::string line;
    std::size_t line_count = 0;
    bool duplicate = false;
    while (std::getline(input, line)) {
        if (++line_count > max_identity_lines) {
            add_issue(assessment, IdentitySourceIssue::FileTooLarge);
            return assessment;
        }
        line = trim(line);
        if (line.empty() || line[0] == '#') continue;
        const auto equals = line.find('=');
        if (equals == std::string::npos) {
            add_issue(assessment, IdentitySourceIssue::InvalidField);
            return assessment;
        }
        const auto key = trim(line.substr(0, equals));
        const auto value = trim(line.substr(equals + 1));
        if (!text_ok(key) || value.size() > max_identity_text) {
            add_issue(assessment, IdentitySourceIssue::InvalidField);
            return assessment;
        }
        if (!values.emplace(key, value).second) duplicate = true;
    }
    if (duplicate) {
        add_issue(assessment, IdentitySourceIssue::InvalidField);
        return assessment;
    }
    const auto get = [&](const char* key) -> std::optional<std::string> {
        const auto found = values.find(key);
        if (found == values.end() || found->second.empty()) return std::nullopt;
        return found->second;
    };
    const auto required = [&](const char* key) -> std::optional<std::string> {
        const auto value = get(key);
        if (!value) add_issue(assessment, IdentitySourceIssue::MissingField);
        return value;
    };

    std::uint64_t version{};
    const auto version_text = required("schema_version");
    if (!version_text || !parse_u64(*version_text, version) || version != 1) {
        add_issue(assessment, IdentitySourceIssue::UnsupportedVersion);
        return assessment;
    }
    const auto trust_claim = get("production_trust_claim");
    if (trust_claim && *trust_claim != "0") {
        add_issue(assessment, IdentitySourceIssue::ProductionTrustClaimRejected);
        return assessment;
    }

    const auto journal_id = required("journal_id");
    const auto writer_epoch_text = required("writer_epoch");
    const auto run_id = required("run_id");
    const auto instance_text = required("instance_id");
    const auto day_text = required("trading_day");
    const auto account = required("account");
    const auto environment = required("environment");
    const auto broker = required("broker");
    const auto contract_exchange = required("contract_exchange");
    const auto contract_instrument = required("contract_instrument");
    const auto universe_text = required("contract_universe");
    const auto config_id = required("config_id");
    const auto config_crc_text = required("config_crc32");
    const auto config_profile = required("config_profile");
    const auto recovery_text = required("recovery_epoch");
    const auto loss_text = required("loss_generation");
    const auto latch_text = required("latch_version");
    const auto source = required("source");
    const auto session = required("session");
    const auto session_epoch_text = required("session_epoch");
    const auto source_id = required("source_id");
    const auto source_version = required("source_version");
    if (assessment.issues.size() != 0) return assessment;
    std::uint64_t writer_epoch{}, instance{}, day_value{}, config_crc{}, recovery{}, loss{}, latch{};
    std::uint64_t session_epoch{};
    if (!parse_u64(*writer_epoch_text, writer_epoch) || writer_epoch == 0 ||
        !parse_u64(*instance_text, instance) || instance == 0 ||
        !parse_u64(*day_text, day_value) ||
        !parse_u64(*config_crc_text, config_crc) ||
        config_crc > std::numeric_limits<std::uint32_t>::max() ||
        !parse_u64(*recovery_text, recovery) || recovery == 0 ||
        !parse_u64(*loss_text, loss) ||
        !parse_u64(*latch_text, latch) ||
        !parse_u64(*session_epoch_text, session_epoch) || session_epoch == 0 ||
        day_value > std::numeric_limits<int>::max() ||
        !text_ok(*journal_id) || !text_ok(*run_id) || !text_ok(*account) ||
        !text_ok(*environment) || !text_ok(*broker) || !text_ok(*contract_exchange) ||
        !text_ok(*contract_instrument) || !text_ok(*config_id) ||
        !text_ok(*config_profile) || !text_ok(*source) || !text_ok(*session) ||
        !text_ok(*source_id) || !text_ok(*source_version)) {
        add_issue(assessment, IdentitySourceIssue::InvalidField);
        return assessment;
    }
    TradingDay day{static_cast<int>(day_value)};
    if (!day.valid()) {
        add_issue(assessment, IdentitySourceIssue::InvalidField);
        return assessment;
    }
    std::vector<InstrumentKey> contracts;
    if (!parse_contracts(*universe_text, contracts)) {
        add_issue(assessment, IdentitySourceIssue::InvalidField);
        return assessment;
    }
    InstrumentKey contract{*contract_exchange, *contract_instrument};
    if (std::find(contracts.begin(), contracts.end(), contract) == contracts.end()) {
        add_issue(assessment, IdentitySourceIssue::InvalidField);
        return assessment;
    }
    RecoveryIdentityFact identity;
    identity.provenance = IdentityProvenance::ExternalConfigUnverified;
    identity.journal = JournalIdentity{JournalId{*journal_id}, WriterEpoch{writer_epoch}};
    identity.run = RunId{*run_id};
    identity.instance = instance;
    identity.day = day;
    identity.contract = contract;
    identity.config = CoreConfigIdentity{*config_id, static_cast<std::uint32_t>(config_crc),
                                        *config_profile};
    identity.recovery_epoch = RecoveryEpoch{recovery};
    identity.loss_generation = LossGeneration{loss};
    identity.latch_version = GateLatchVersion{latch};
    identity.account = ExternalAccountIdentity{*account, *environment, *broker};
    identity.external_session = SourceSessionIdentity{*source, *session, session_epoch};
    if (validate_recovery_identity(identity) != EvidenceError::None) {
        add_issue(assessment, IdentitySourceIssue::InvalidField);
        return assessment;
    }
    assessment.loaded = true;
    assessment.expected = identity;
    assessment.contracts = std::move(contracts);
    assessment.source_id = *source_id;
    assessment.source_version = *source_version;
    assessment.production_trust_available = false;
    assessment.issues.push_back(IdentitySourceIssue::ProductionTrustUnavailable);
    return assessment;
}

EvidenceError validate_observed_identity_against_source(
    const RecoveryIdentityFact& observed,
    const ExpectedIdentityRecord& expected) noexcept {
    const auto expected_error = validate_recovery_identity(expected.identity);
    if (expected_error != EvidenceError::None) return expected_error;
    if (expected.contracts.empty() ||
        std::find(expected.contracts.begin(), expected.contracts.end(),
                  observed.contract) == expected.contracts.end()) {
        return EvidenceError::WrongIdentity;
    }
    return validate_identity_against_expected(observed, expected.identity);
}

std::string_view external_source_kind_name(ExternalSourceKind kind) noexcept {
    switch (kind) {
    case ExternalSourceKind::VendorNeutralReadOnly: return "VendorNeutralReadOnly";
    case ExternalSourceKind::CtpReadOnly: return "CtpReadOnly";
    case ExternalSourceKind::FakeSynthetic: return "FakeSynthetic";
    }
    return "InvalidSourceKind";
}

bool ctp_sdk_available() noexcept { return false; }

ExternalSourceCapabilities ctp_read_only_capabilities() noexcept {
    ExternalSourceCapabilities capabilities;
    capabilities.kind = ExternalSourceKind::CtpReadOnly;
    capabilities.vendor = "CTP";
    capabilities.profile = "ctp.readonly.unconfigured";
    capabilities.sdk_available = false;
    capabilities.capabilities_known = false;
    capabilities.production_trusted = false;
    return capabilities;
}

ExternalSourceCapabilities fake_read_only_capabilities() noexcept {
    ExternalSourceCapabilities capabilities;
    capabilities.kind = ExternalSourceKind::FakeSynthetic;
    capabilities.vendor = "Fake";
    capabilities.profile = "p03.r3b0.fake.v1";
    capabilities.sdk_available = false;
    capabilities.capabilities_known = true;
    capabilities.supports_order_query = true;
    capabilities.supports_trade_query = true;
    capabilities.supports_position_query = true;
    capabilities.supports_funds_query = true;
    capabilities.supports_lossless_tail = true;
    capabilities.production_trusted = false;
    return capabilities;
}

std::string_view external_source_contract_status_name(
    ExternalSourceContractStatus status) noexcept {
    switch (status) {
    case ExternalSourceContractStatus::ValidForSyntheticTest: return "ValidForSyntheticTest";
    case ExternalSourceContractStatus::SdkUnavailable: return "SdkUnavailable";
    case ExternalSourceContractStatus::ProductionTrustUnavailable:
        return "ProductionTrustUnavailable";
    case ExternalSourceContractStatus::Invalid: return "Invalid";
    }
    return "InvalidStatus";
}

ExternalSourceContractAssessment validate_external_source_contract(
    const ExternalSourceCapabilities& capabilities) {
    ExternalSourceContractAssessment assessment;
    assessment.production_trust_available = false;
    assessment.synthetic = capabilities.kind == ExternalSourceKind::FakeSynthetic;
    if (capabilities.production_trusted) {
        assessment.status = ExternalSourceContractStatus::ProductionTrustUnavailable;
        assessment.detail = "caller cannot declare production trust";
        return assessment;
    }
    if (capabilities.kind == ExternalSourceKind::FakeSynthetic) {
        if (!capabilities.capabilities_known || !capabilities.supports_order_query ||
            !capabilities.supports_trade_query || !capabilities.supports_position_query ||
            !capabilities.supports_funds_query) {
            assessment.status = ExternalSourceContractStatus::Invalid;
            assessment.detail = "synthetic source capability incomplete";
            return assessment;
        }
        assessment.status = ExternalSourceContractStatus::ValidForSyntheticTest;
        assessment.detail = "synthetic test source only";
        return assessment;
    }
    if (capabilities.kind == ExternalSourceKind::CtpReadOnly) {
        if (!capabilities.sdk_available) {
            assessment.status = ExternalSourceContractStatus::SdkUnavailable;
            assessment.detail = "CTP SDK/headers/libraries not available";
            return assessment;
        }
        assessment.status = ExternalSourceContractStatus::ProductionTrustUnavailable;
        assessment.detail = "CTP read-only source has no production trust attestation";
        return assessment;
    }
    if (!capabilities.capabilities_known) {
        assessment.status = ExternalSourceContractStatus::ProductionTrustUnavailable;
        assessment.detail = "vendor-neutral capabilities unknown";
        return assessment;
    }
    assessment.status = ExternalSourceContractStatus::ProductionTrustUnavailable;
    assessment.detail = "no trusted external source implementation";
    return assessment;
}

std::vector<ExternalQueryFrame> query_frames_from_read(
    const ExternalFactReadResult& result) {
    std::vector<ExternalQueryFrame> frames;
    for (const auto& observation : result.coverages) {
        ExternalQueryFrame frame;
        frame.query = observation.fact.identity.query;
        frame.kind = observation.fact.scope.kind;
        frame.source = observation.fact.identity.source_session.source;
        frame.session = observation.fact.identity.source_session.session;
        frame.session_epoch = observation.fact.identity.source_session.epoch;
        frame.recovery_epoch = observation.fact.identity.recovery_epoch;
        frame.loss_generation = observation.fact.identity.loss_generation;
        frame.account = observation.fact.identity.account;
        frame.day = observation.fact.scope.first_day;
        frame.contracts = observation.fact.scope.instruments;
        frame.profile = observation.fact.profile_version;
        frame.request_sequence = observation.fact.identity.query.serial;
        frame.response_sequence = observation.fact.identity.query.serial;
        frame.observation_version = observation.observation_version;
        frame.end = observation.fact.end;
        frame.boundary = observation.fact.boundary;
        frame.live_report_sequence = 0;
        frame.session_changed = false;
        frame.disconnected = false;
        frames.push_back(std::move(frame));
    }
    return frames;
}

std::string_view coverage_consistency_status_name(
    CoverageConsistencyStatus status) noexcept {
    switch (status) {
    case CoverageConsistencyStatus::ConsistentForDeclaredScope:
        return "ConsistentForDeclaredScope";
    case CoverageConsistencyStatus::NotQueried: return "NotQueried";
    case CoverageConsistencyStatus::QueryFailed: return "QueryFailed";
    case CoverageConsistencyStatus::Partial: return "Partial";
    case CoverageConsistencyStatus::CoverageUnknown: return "CoverageUnknown";
    case CoverageConsistencyStatus::Conflict: return "Conflict";
    case CoverageConsistencyStatus::SessionChanged: return "SessionChanged";
    case CoverageConsistencyStatus::NeedsReview: return "NeedsReview";
    }
    return "InvalidStatus";
}

CoverageConsistencyResult assess_coverage_consistency(
    const std::vector<ExternalQueryFrame>& frames,
    const ExternalSourceCapabilities& capabilities) {
    CoverageConsistencyResult result;
    result.production_trust_available = false;
    result.synthetic = capabilities.kind == ExternalSourceKind::FakeSynthetic && !capabilities.production_trusted;
    if (frames.empty()) {
        result.status = CoverageConsistencyStatus::NotQueried;
        result.issues.push_back("no external query frames");
        return result;
    }
    if (capabilities.production_trusted) {
        result.status = CoverageConsistencyStatus::Conflict;
        result.issues.push_back("caller cannot declare production trust");
        return result;
    }
    const auto& first = frames.front();
    if (!text_ok(first.source) || !text_ok(first.session) || !text_ok(first.account) ||
        !text_ok(first.profile) || !first.day.valid() || first.contracts.empty() ||
        first.session_epoch == 0 || first.recovery_epoch.value == 0) {
        result.status = CoverageConsistencyStatus::Conflict;
        result.issues.push_back("invalid coverage frame identity");
        return result;
    }
    bool any_failed = false;
    bool any_partial = false;
    bool any_unknown = false;
    bool session_changed = false;
    std::set<std::pair<std::uint64_t, std::uint64_t>> query_serials;
    std::uint64_t previous_sequence = 0;
    for (const auto& frame : frames) {
        if (frame.session_changed || frame.disconnected) session_changed = true;
        if (frame.end == QueryEndStatus::Failed) any_failed = true;
        if (frame.end == QueryEndStatus::Incomplete) any_partial = true;
        if (frame.boundary == CoverageBoundaryMethod::Unknown) any_unknown = true;
        if (frame.boundary == CoverageBoundaryMethod::SimRevisionWithLosslessTail &&
            !capabilities.supports_lossless_tail) any_unknown = true;
        if (frame.boundary == CoverageBoundaryMethod::VerifiedStreamWatermark &&
            !capabilities.supports_verified_watermark) any_unknown = true;
        if (frame.boundary == CoverageBoundaryMethod::ExternalQuiescenceAndFullHistory &&
            !capabilities.supports_external_quiescence) any_unknown = true;
        if (frame.source != first.source || frame.session != first.session ||
            frame.session_epoch != first.session_epoch ||
            frame.recovery_epoch != first.recovery_epoch ||
            frame.loss_generation != first.loss_generation ||
            frame.account != first.account || frame.day != first.day ||
            frame.contracts != first.contracts || frame.profile != first.profile ||
            frame.boundary != first.boundary || frame.live_report_sequence != first.live_report_sequence) {
            result.status = CoverageConsistencyStatus::Conflict;
            result.issues.push_back("coverage frames do not share a common boundary");
            return result;
        }
        if (!query_serials.insert({frame.query.instance, frame.response_sequence}).second ||
            (previous_sequence != 0 && frame.response_sequence <= previous_sequence)) {
            result.status = CoverageConsistencyStatus::Conflict;
            result.issues.push_back("query response sequence is not strictly increasing");
            return result;
        }
        previous_sequence = frame.response_sequence;
    }
    if (session_changed) {
        result.status = CoverageConsistencyStatus::SessionChanged;
        result.issues.push_back("source session changed/disconnected during queries");
        return result;
    }
    if (any_failed) {
        result.status = CoverageConsistencyStatus::QueryFailed;
        result.issues.push_back("at least one external query failed");
        return result;
    }
    if (any_partial) {
        result.status = CoverageConsistencyStatus::Partial;
        result.issues.push_back("at least one external query is incomplete");
        return result;
    }
    if (any_unknown) {
        result.status = CoverageConsistencyStatus::CoverageUnknown;
        result.issues.push_back("coverage boundary cannot be proven");
        return result;
    }
    result.status = CoverageConsistencyStatus::ConsistentForDeclaredScope;
    result.fence.source = first.source;
    result.fence.session = first.session;
    result.fence.profile = first.profile;
    result.fence.account = first.account;
    result.fence.day = first.day;
    result.fence.contracts = first.contracts;
    result.fence.session_epoch = first.session_epoch;
    result.fence.request_sequence = frames.front().request_sequence;
    result.fence.response_sequence = frames.back().response_sequence;
    result.fence.observation_version = frames.back().observation_version;
    result.fence.live_report_sequence = first.live_report_sequence;
    result.fence.recovery_epoch = first.recovery_epoch;
    result.fence.loss_generation = first.loss_generation;
    result.fence.boundary = first.boundary;
    result.fence.synthetic = result.synthetic;
    return result;
}

std::string_view unknown_send_resolution_status_name(
    UnknownSendResolutionStatus status) noexcept {
    switch (status) {
    case UnknownSendResolutionStatus::Unresolved: return "Unresolved";
    case UnknownSendResolutionStatus::ResolvedAccepted: return "ResolvedAccepted";
    case UnknownSendResolutionStatus::ResolvedRejected: return "ResolvedRejected";
    case UnknownSendResolutionStatus::ProvenNotSent: return "ProvenNotSent";
    case UnknownSendResolutionStatus::Conflict: return "Conflict";
    }
    return "InvalidStatus";
}

UnknownSendResolutionResult resolve_unknown_send(
    const UnknownSendFact& fact, const ExternalFactReadResult& external,
    const CoverageConsistencyResult& consistency) {
    UnknownSendResolutionResult result;
    result.fact = fact;
    result.retry_permitted = false;
    if (validate_unknown_send(fact) != EvidenceError::None) {
        result.status = UnknownSendResolutionStatus::Conflict;
        result.detail = "invalid unknown-send fact";
        return result;
    }
    if (consistency.status != CoverageConsistencyStatus::ConsistentForDeclaredScope) {
        result.status = UnknownSendResolutionStatus::Unresolved;
        result.detail = "external coverage consistency is not proven";
        return result;
    }
    std::vector<const OrderObservationFact*> matches;
    for (const auto& order : external.orders) {
        bool match = order.local_order && *order.local_order == fact.order;
        if (!match && fact.external_order && order.external_order) {
            const SourceSessionIdentity fact_session = fact.coverage
                ? fact.coverage->source_session
                : SourceSessionIdentity{consistency.fence.source, consistency.fence.session,
                                        consistency.fence.session_epoch};
            match = compare_external_aliases(*fact.external_order, fact_session,
                                             *order.external_order, order.source_session) ==
                ExternalAliasMatch::Match;
        }
        if (match) matches.push_back(&order);
    }
    if (matches.size() > 1) {
        result.status = UnknownSendResolutionStatus::Conflict;
        result.detail = "multiple external orders match one unknown send";
        return result;
    }
    if (matches.empty()) {
        if (fact.journal_prefix_confirmed && !fact.may_have_been_sent) {
            result.status = UnknownSendResolutionStatus::ProvenNotSent;
            result.detail = "local durable evidence plus complete coverage proves not sent";
        } else {
            result.status = UnknownSendResolutionStatus::Unresolved;
            result.detail = "external absence does not prove not sent";
        }
        return result;
    }
    const auto& order = *matches.front();
    result.evidence_refs.push_back("external.orders");
    if (fact.kind == UnknownSendKind::Cancel) {
        if (order.cancel_state == CancelState::Succeeded) {
            result.status = UnknownSendResolutionStatus::ResolvedAccepted;
            result.detail = "external cancel succeeded";
        } else if (order.cancel_state == CancelState::Rejected) {
            result.status = UnknownSendResolutionStatus::ResolvedRejected;
            result.detail = "external cancel rejected";
        } else {
            result.status = UnknownSendResolutionStatus::Unresolved;
            result.detail = "external cancel outcome not proven";
        }
        return result;
    }
    switch (order.status) {
    case ExternalOrderStatus::Rejected:
        result.status = UnknownSendResolutionStatus::ResolvedRejected;
        result.detail = "external order rejected";
        break;
    case ExternalOrderStatus::Working:
    case ExternalOrderStatus::PartiallyFilled:
    case ExternalOrderStatus::Filled:
    case ExternalOrderStatus::Canceled:
        result.status = UnknownSendResolutionStatus::ResolvedAccepted;
        result.detail = "external order accepted";
        break;
    case ExternalOrderStatus::Unknown:
    default:
        result.status = UnknownSendResolutionStatus::Unresolved;
        result.detail = "external order state unknown";
        break;
    }
    return result;
}

std::string_view generation_source_status_name(GenerationSourceStatus status) noexcept {
    switch (status) {
    case GenerationSourceStatus::Missing: return "Missing";
    case GenerationSourceStatus::Uninitialized: return "Uninitialized";
    case GenerationSourceStatus::ValidUnverified: return "ValidUnverified";
    case GenerationSourceStatus::ProductionTrusted: return "ProductionTrusted";
    }
    return "InvalidStatus";
}

GenerationSourceAssessment validate_generation_source(
    const GenerationSourceRecord& record) {
    GenerationSourceAssessment assessment;
    assessment.production_trust_available = false;
    if (!record.journal.valid() || !record.run.valid() ||
        !text_ok(record.source_id) || !text_ok(record.source_version)) {
        assessment.status = GenerationSourceStatus::Missing;
        assessment.issues.push_back(IdentitySourceIssue::MissingField);
        return assessment;
    }
    if (record.recovery_epoch.value == 0) {
        assessment.status = GenerationSourceStatus::Uninitialized;
        assessment.issues.push_back(IdentitySourceIssue::InvalidField);
        if (record.loss_generation.value != 0 || record.latch_version.value != 0) {
            assessment.issues.push_back(IdentitySourceIssue::GenerationMismatch);
        }
        return assessment;
    }
    assessment.status = GenerationSourceStatus::ValidUnverified;
    assessment.issues.push_back(IdentitySourceIssue::ProductionTrustUnavailable);
    return assessment;
}

bool marker_generation_matches(
    const GenerationSourceRecord& record, const ReplayMarkerInfo& marker) noexcept {
    return record.run.value == std::to_string(marker.run_id) &&
        record.recovery_epoch.value == marker.recovery_epoch &&
        record.loss_generation.value == marker.loss_generation &&
        record.latch_version.value == marker.latch_version;
}

AuditSourceAssessment validate_audit_source(const AuditSourceRecord& record) {
    AuditSourceAssessment assessment;
    assessment.production_trust_available = false;
    if (!text_ok(record.source_id) || !text_ok(record.source_version)) {
        assessment.issues.push_back(IdentitySourceIssue::MissingField);
    }
    if (validate_audit_incomplete(record.audit) != EvidenceError::None) {
        assessment.issues.push_back(IdentitySourceIssue::InvalidField);
    }
    assessment.valid = assessment.issues.empty();
    assessment.issues.push_back(IdentitySourceIssue::ProductionTrustUnavailable);
    return assessment;
}

} // namespace r3
} // namespace p03


