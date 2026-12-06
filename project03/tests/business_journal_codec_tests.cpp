#include "test.hpp"
#include "p03/business_journal_codec.hpp"
#include "p03/journal_format.hpp"
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

using namespace p03;
namespace {
JournalIdentity identity(){return {{"r2b1.codec.journal"},{1}};}
JournalFileHeader header(){return {identity().journal,identity().writer_epoch,journal_max_record_payload,journal_max_batch_bytes};}
TradingDay day(int ymd){return {ymd};}
CoreConfig sample_config(){
    Contract contract{"rb2701","rb","SHFE","contract.v1",day(20261206),3900,4100,1,1,10,1,true};
    TradingCalendar calendar("cal.v1",{{day(20261206),0,86400,day(20261206)}});
    PositionAnchor anchor{"acct","rb2701",day(20261206),1,"fixture.day.v1",{1,2,3,4}};
    return CoreConfig{1,1,contract,std::move(calendar),anchor,RiskLimits{},CapacityLimits{},
        StrategyId{"fixture.default.strategy"},TradeEvidenceMode::Fixture};
}
EvidenceStamp stamp(){return {EvidenceOrigin::LocalFixture,"fixture.trade",1,std::uint64_t{5},true};}
ObservationMetadata meta(){return {"fixture.src","p03.fixture.v1","p03.fixture.day.v1","FIXTURE_UNIT",1,2};}
EvidenceHeader evidence_header(OrderId order){return {order,"acct",day(20261206),stamp()};}
OrderId oid(std::uint64_t serial){return {1,serial};}
Trade sample_trade(){
    Trade value;
    value.key={"acct",day(20261206),"SHFE","p03.fixture.day.v1","trade-1"};
    value.order=oid(2);value.instrument="rb2701";value.side=Side::Buy;value.offset=Offset::Open;
    value.quantity=2;value.price=4000;
    return value;
}
BusinessEvent submit_order(){
    SubmitOrder value;
    value.intent={"acct","rb2701",day(20261206),Side::Buy,Offset::Open,4000,3};
    value.session={day(20261206),36000,day(20261206)};
    value.client_id=ClientOrderId{"cli","c1"};
    value.strategy=StrategyId{"fixture.default.strategy"};
    return value;
}
std::vector<BusinessEvent> all_events(){
    std::vector<BusinessEvent> events;
    events.push_back(submit_order());
    events.push_back(ReferenceMark{4000});
    events.push_back(WorkingReport{evidence_header(oid(1))});
    events.push_back(CumulativeReport{evidence_header(oid(1)),2});
    events.push_back(TerminalReport{evidence_header(oid(1)),TerminalProof{TerminalKind::Filled,3}});
    events.push_back(TradeReport{sample_trade(),stamp(),Channel::Push});
    events.push_back(RequestCancel{oid(1)});
    events.push_back(CancelReport{evidence_header(oid(1)),{1,3},CancelState::Succeeded});
    events.push_back(OrderTimeout{oid(1)});
    events.push_back(KillRequested{});
    events.push_back(DayBoundary{day(20261207)});
    ObservePosition position;
    position.observation.day=day(20261206);position.observation.observation_id=9;
    position.observation.reported={1,2,3,4};position.observation.account="acct";
    position.observation.instrument="rb2701";position.observation.origin=EvidenceOrigin::LocalFixture;
    position.observation.metadata=meta();position.observation.shape="p03.fixture.four-buckets.v1";
    events.push_back(position);
    ObserveSettlement settlement;
    settlement.observation={day(20261206),10,6,"acct",EvidenceOrigin::LocalFixture,meta()};
    events.push_back(settlement);
    ObserveFunds funds;
    funds.observation.account="acct";funds.observation.day=day(20261206);
    funds.observation.position_epoch=1;funds.observation.snapshot_id=11;
    funds.observation.external_available=100000;funds.observation.origin=EvidenceOrigin::LocalFixture;
    funds.observation.coverage.push_back({{1,1},CoverageStatus::Proven,500,"deduction-1"});
    funds.observation.coverage.push_back({{1,2},CoverageStatus::Unknown,0,""});
    funds.observation.metadata=meta();
    events.push_back(funds);
    events.push_back(RequestFutureOperation{FutureOperation::SendOrder});
    events.push_back(LocalRuntimeFault{{"acct",{"SHFE","rb2701"},day(20261206),1},1,{2,3,1}});
    return events;
}
bool same_stamp(const EvidenceStamp& a,const EvidenceStamp& b){
    return a.origin==b.origin && a.source==b.source && a.epoch==b.epoch &&
        a.sequence==b.sequence && a.comparable==b.comparable;
}
bool same_meta(const ObservationMetadata& a,const ObservationMetadata& b){return a==b;}
bool same_header(const EvidenceHeader& a,const EvidenceHeader& b){
    return a.order==b.order && a.account==b.account && a.day==b.day && same_stamp(a.stamp,b.stamp);
}
bool same_trade(const Trade& a,const Trade& b){return a==b;}
bool same_event(const BusinessEvent& a,const BusinessEvent& b){
    if(a.index()!=b.index())return false;
    return std::visit([&](const auto& x)->bool{
        using T=std::decay_t<decltype(x)>;
        const auto& y=std::get<T>(b);
        if constexpr(std::is_same_v<T,SubmitOrder>){
            return x.intent==y.intent && x.session.civil_date==y.session.civil_date &&
                x.session.second==y.session.second && x.session.trading_day==y.session.trading_day &&
                x.client_id==y.client_id && x.strategy==y.strategy;
        }else if constexpr(std::is_same_v<T,ReferenceMark>)return x.price==y.price;
        else if constexpr(std::is_same_v<T,WorkingReport>)return same_header(x.header,y.header);
        else if constexpr(std::is_same_v<T,CumulativeReport>)return same_header(x.header,y.header) && x.quantity==y.quantity;
        else if constexpr(std::is_same_v<T,TerminalReport>)return same_header(x.header,y.header) &&
            x.proof.kind==y.proof.kind && x.proof.exact_quantity==y.proof.exact_quantity;
        else if constexpr(std::is_same_v<T,TradeReport>)return same_trade(x.trade,y.trade) &&
            same_stamp(x.stamp,y.stamp) && x.channel==y.channel;
        else if constexpr(std::is_same_v<T,RequestCancel> || std::is_same_v<T,OrderTimeout>)return x.order==y.order;
        else if constexpr(std::is_same_v<T,CancelReport>)return same_header(x.header,y.header) &&
            x.action==y.action && x.state==y.state;
        else if constexpr(std::is_same_v<T,KillRequested>)return true;
        else if constexpr(std::is_same_v<T,DayBoundary>)return x.next_day==y.next_day;
        else if constexpr(std::is_same_v<T,ObservePosition>){
            const auto& p=x.observation;const auto& q=y.observation;
            return p.day==q.day && p.observation_id==q.observation_id && p.reported==q.reported &&
                p.account==q.account && p.instrument==q.instrument && p.origin==q.origin &&
                same_meta(p.metadata,q.metadata) && p.shape==q.shape;
        }else if constexpr(std::is_same_v<T,ObserveSettlement>){
            const auto& p=x.observation;const auto& q=y.observation;
            return p.day==q.day && p.record_id==q.record_id && p.reported_total==q.reported_total &&
                p.account==q.account && p.origin==q.origin && same_meta(p.metadata,q.metadata);
        }else if constexpr(std::is_same_v<T,ObserveFunds>){
            const auto& p=x.observation;const auto& q=y.observation;
            if(p.account!=q.account || p.day!=q.day || p.position_epoch!=q.position_epoch ||
               p.snapshot_id!=q.snapshot_id || p.external_available!=q.external_available ||
               p.origin!=q.origin || p.coverage.size()!=q.coverage.size() ||
               !same_meta(p.metadata,q.metadata))return false;
            for(std::size_t i=0;i<p.coverage.size();++i){
                const auto& m=p.coverage[i];const auto& n=q.coverage[i];
                if(m.resource!=n.resource || m.status!=n.status || m.amount!=n.amount ||
                   m.external_deduction_id!=n.external_deduction_id)return false;
            }
            return true;
        }else if constexpr(std::is_same_v<T,RequestFutureOperation>)return x.operation==y.operation;
        else{
            return x.scope.account==y.scope.account && x.scope.contract==y.scope.contract &&
                x.scope.day==y.scope.day && x.scope.position_epoch==y.scope.position_epoch &&
                x.instance==y.instance && x.fault==y.fault;
        }
    },a);
}
bool same_result(const StepResult& a,const StepResult& b){
    return a.error==b.error && a.applied==b.applied && a.command==b.command &&
        a.core_sequence==b.core_sequence && a.ingress_sequence==b.ingress_sequence &&
        a.admission==b.admission && a.order==b.order && a.cancel==b.cancel;
}
bool same_input(const BusinessInput& a,const BusinessInput& b){
    return same_event(a.event,b.event) && a.logical_time==b.logical_time && a.event_seq==b.event_seq;
}
bool same_decision(const BusinessDecision& a,const BusinessDecision& b){
    return a.event_seq==b.event_seq && a.input_batch==b.input_batch &&
        a.input_last_sequence==b.input_last_sequence && same_result(a.result,b.result);
}
bool same_digest(const BusinessStateDigest& a,const BusinessStateDigest& b){
    return a.through_event_seq==b.through_event_seq && a.core_sequence==b.core_sequence &&
        a.canonical_crc32==b.canonical_crc32 && a.canonical_size==b.canonical_size &&
        a.config_digest==b.config_digest && a.trading_day==b.trading_day && a.anchor_epoch==b.anchor_epoch;
}
bool same_config(const CoreConfig& a,const CoreConfig& b){
    return a.instance==b.instance && a.next_order==b.next_order &&
        a.contract.instrument==b.contract.instrument && a.contract.product==b.contract.product &&
        a.contract.exchange==b.contract.exchange && a.contract.version==b.contract.version &&
        a.contract.day==b.contract.day && a.contract.low==b.contract.low && a.contract.high==b.contract.high &&
        a.contract.tick_step==b.contract.tick_step && a.contract.min_lots==b.contract.min_lots &&
        a.contract.max_lots==b.contract.max_lots && a.contract.lot_step==b.contract.lot_step &&
        a.contract.synthetic_fixture==b.contract.synthetic_fixture &&
        a.calendar.version()==b.calendar.version() && a.calendar.windows().size()==b.calendar.windows().size() &&
        std::equal(a.calendar.windows().begin(),a.calendar.windows().end(),b.calendar.windows().begin(),
            [](const SessionWindow& x,const SessionWindow& y){
                return x.civil_date==y.civil_date && x.begin_second==y.begin_second &&
                    x.end_second==y.end_second && x.trading_day==y.trading_day;
            }) &&
        a.anchor.account==b.anchor.account && a.anchor.instrument==b.anchor.instrument &&
        a.anchor.day==b.anchor.day && a.anchor.epoch==b.anchor.epoch &&
        a.anchor.trade_coverage==b.anchor.trade_coverage && a.anchor.booked==b.anchor.booked &&
        a.risk.max_order==b.risk.max_order && a.risk.max_abs_net==b.risk.max_abs_net &&
        a.risk.max_gross==b.risk.max_gross && a.risk.local_funds==b.risk.local_funds &&
        a.risk.safety_buffer==b.risk.safety_buffer &&
        a.risk.opening_margin_per_lot==b.risk.opening_margin_per_lot &&
        a.risk.fee_per_lot==b.risk.fee_per_lot && a.risk.anchor_margin==b.risk.anchor_margin &&
        a.risk.max_deviation==b.risk.max_deviation && a.risk.max_mark_age==b.risk.max_mark_age &&
        a.risk.order_rate==b.risk.order_rate && a.risk.rate_window==b.risk.rate_window &&
        a.capacity.orders==b.capacity.orders && a.capacity.trades==b.capacity.trades &&
        a.capacity.quarantine==b.capacity.quarantine && a.capacity.observations==b.capacity.observations &&
        a.capacity.evidence_streams_per_order==b.capacity.evidence_streams_per_order &&
        a.capacity.cancel_actions_per_order==b.capacity.cancel_actions_per_order &&
        a.strategy==b.strategy && a.trade_evidence_mode==b.trade_evidence_mode;
}
bool same_marker(const BusinessRecoveryMarker& a,const BusinessRecoveryMarker& b){
    return a.run_id==b.run_id && same_config(a.config,b.config) &&
        a.initial_event_seq==b.initial_event_seq && a.initial_canonical_crc32==b.initial_canonical_crc32 &&
        a.config_digest==b.config_digest && a.recovery_epoch==b.recovery_epoch &&
        a.loss_generation==b.loss_generation && a.latch_version==b.latch_version;
}
std::vector<std::byte> hex(std::string_view text){
    std::vector<std::byte> bytes;
    for(std::size_t i=0;i+1<text.size();i+=2){
        const auto nibble=[](char c)->unsigned{
            if(c>='0' && c<='9')return static_cast<unsigned>(c-'0');
            if(c>='a' && c<='f')return static_cast<unsigned>(c-'a'+10);
            if(c>='A' && c<='F')return static_cast<unsigned>(c-'A'+10);
            return 0;
        };
        bytes.push_back(std::byte{static_cast<unsigned char>((nibble(text[i])<<4)|nibble(text[i+1]))});
    }
    return bytes;
}
}
TEST_CASE(BUSINESS_CODEC_input_round_trip_all_events){
    for(const auto& event:all_events()){
        const BusinessInput input{event,123,7};
        const auto encoded=encode_business_input(input);
        CHECK_EQ(encoded.error,BusinessCodecError::None);
        const auto decoded=decode_business_input(encoded.bytes);
        CHECK_EQ(decoded.error,BusinessCodecError::None);
        CHECK(decoded.value);
        if(decoded.value)CHECK(same_input(input,*decoded.value));
    }
}
TEST_CASE(BUSINESS_CODEC_submit_order_optional_absence){
    SubmitOrder value;
    value.intent={"acct","rb2701",day(20261206),Side::Sell,Offset::CloseToday,4000,1};
    value.session={day(20261206),100,day(20261206)};
    const BusinessInput input{value,5,1};
    const auto encoded=encode_business_input(input);
    CHECK_EQ(encoded.error,BusinessCodecError::None);
    const auto decoded=decode_business_input(encoded.bytes);
    CHECK_EQ(decoded.error,BusinessCodecError::None);
    if(decoded.value)CHECK(same_input(input,*decoded.value));
}
TEST_CASE(BUSINESS_CODEC_decision_round_trip){
    BusinessDecision value;
    value.event_seq=4;value.input_batch=2;value.input_last_sequence=9;
    value.result.error=Error::EvidenceConflict;value.result.applied=true;
    value.result.command={1,6};value.result.core_sequence=10;value.result.ingress_sequence=11;
    value.result.admission=InputAdmission::RejectedEvidenceFact;
    value.result.order=oid(2);value.result.cancel={1,3};
    const auto encoded=encode_business_decision(value);
    CHECK_EQ(encoded.error,BusinessCodecError::None);
    const auto decoded=decode_business_decision(encoded.bytes);
    CHECK_EQ(decoded.error,BusinessCodecError::None);
    CHECK(decoded.value);
    if(decoded.value)CHECK(same_decision(value,*decoded.value));
}
TEST_CASE(BUSINESS_CODEC_digest_round_trip){
    const BusinessStateDigest value{12,34,0x11223344,5678,0x55667788,day(20261206),9};
    const auto encoded=encode_business_state_digest(value);
    CHECK_EQ(encoded.error,BusinessCodecError::None);
    const auto decoded=decode_business_state_digest(encoded.bytes);
    CHECK_EQ(decoded.error,BusinessCodecError::None);
    CHECK(decoded.value);
    if(decoded.value)CHECK(same_digest(value,*decoded.value));
}
TEST_CASE(BUSINESS_CODEC_marker_round_trip_and_digest){
    const auto config=sample_config();
    const BusinessRecoveryMarker value{7,config,1,0x12345678,business_config_crc32(config),11,22,33};
    const auto encoded=encode_business_recovery_marker(value);
    CHECK_EQ(encoded.error,BusinessCodecError::None);
    const auto decoded=decode_business_recovery_marker(encoded.bytes);
    CHECK_EQ(decoded.error,BusinessCodecError::None);
    CHECK(decoded.value);
    if(decoded.value){
        CHECK(same_marker(value,*decoded.value));
        CHECK_EQ(decoded.value->config_digest,business_config_crc32(config));
        const auto again=encode_business_recovery_marker(*decoded.value);
        CHECK_EQ(again.error,BusinessCodecError::None);
        CHECK(again.bytes==encoded.bytes);
    }
}
TEST_CASE(BUSINESS_CODEC_batch_compatibility){
    JournalBatch batch;
    batch.writer=identity();batch.batch={1};batch.previous_last={0};
    const auto first=encode_business_input(BusinessInput{KillRequested{},1,1});
    const auto second=encode_business_input(BusinessInput{ReferenceMark{4000},2,2});
    CHECK_EQ(first.error,BusinessCodecError::None);
    CHECK_EQ(second.error,BusinessCodecError::None);
    batch.records.push_back({JournalRecordType::TxInput,1,{1},first.bytes});
    batch.records.push_back({JournalRecordType::TxInput,1,{2},second.bytes});
    const auto encoded=encode_journal_batch(batch,header());
    CHECK_EQ(encoded.error,JournalFormatError::None);
    const auto decoded=decode_journal_batch(encoded.bytes,header());
    CHECK_EQ(decoded.error,JournalFormatError::None);
    CHECK_EQ(decoded.batch.records.size(),std::size_t{2});
    if(decoded.batch.records.size()==2){
        const auto a=decode_business_input(decoded.batch.records[0].payload);
        const auto b=decode_business_input(decoded.batch.records[1].payload);
        CHECK_EQ(a.error,BusinessCodecError::None);
        CHECK_EQ(b.error,BusinessCodecError::None);
        CHECK(a.value && same_input(BusinessInput{KillRequested{},1,1},*a.value));
        CHECK(b.value && same_input(BusinessInput{ReferenceMark{4000},2,2},*b.value));
    }
}
TEST_CASE(BUSINESS_CODEC_golden_vectors){
    const auto kill=encode_business_input(BusinessInput{KillRequested{},0x0102030405060708ULL,1});
    CHECK_EQ(kill.error,BusinessCodecError::None);
    CHECK(kill.bytes==hex("0100" "0100" "0A00" "0100000000000000" "0807060504030201"));
    const auto mark=encode_business_input(BusinessInput{ReferenceMark{5},0,2});
    CHECK_EQ(mark.error,BusinessCodecError::None);
    CHECK(mark.bytes==hex("0100" "0100" "0200" "0200000000000000" "0000000000000000" "0500000000000000"));
}
TEST_CASE(BUSINESS_CODEC_string_boundaries){
    auto value=submit_order();
    std::get<SubmitOrder>(value).intent.account=std::string(128,'a');
    const auto ok=encode_business_input(BusinessInput{value,1,1});
    CHECK_EQ(ok.error,BusinessCodecError::None);
    const auto decoded=decode_business_input(ok.bytes);
    CHECK_EQ(decoded.error,BusinessCodecError::None);
    if(decoded.value)CHECK(same_event(value,decoded.value->event));
    std::get<SubmitOrder>(value).intent.account=std::string(129,'a');
    const auto over=encode_business_input(BusinessInput{value,1,1});
    CHECK_EQ(over.error,BusinessCodecError::InvalidLength);
}
TEST_CASE(BUSINESS_CODEC_integer_boundaries){
    for(const auto price:{std::numeric_limits<std::int64_t>::min(),std::numeric_limits<std::int64_t>::max()}){
        const BusinessInput input{ReferenceMark{price},1,1};
        const auto encoded=encode_business_input(input);
        CHECK_EQ(encoded.error,BusinessCodecError::None);
        const auto decoded=decode_business_input(encoded.bytes);
        CHECK_EQ(decoded.error,BusinessCodecError::None);
        if(decoded.value)CHECK(same_input(input,*decoded.value));
    }
    for(const auto ymd:{std::numeric_limits<std::int32_t>::min(),std::numeric_limits<std::int32_t>::max()}){
        const BusinessInput input{DayBoundary{{ymd}},1,1};
        const auto encoded=encode_business_input(input);
        CHECK_EQ(encoded.error,BusinessCodecError::None);
        const auto decoded=decode_business_input(encoded.bytes);
        CHECK_EQ(decoded.error,BusinessCodecError::None);
        if(decoded.value)CHECK(same_input(input,*decoded.value));
    }
}
TEST_CASE(BUSINESS_CODEC_reject_unknown_schema){
    auto bytes=encode_business_input(BusinessInput{KillRequested{},1,1}).bytes;
    bytes[0]=std::byte{2};
    const auto decoded=decode_business_input(bytes);
    CHECK_EQ(decoded.error,BusinessCodecError::UnsupportedSchemaVersion);
    CHECK(!decoded.value);
}
TEST_CASE(BUSINESS_CODEC_reject_unknown_record_kind){
    auto bytes=encode_business_input(BusinessInput{KillRequested{},1,1}).bytes;
    bytes[2]=std::byte{3};
    const auto decoded=decode_business_input(bytes);
    CHECK_EQ(decoded.error,BusinessCodecError::UnknownRecordType);
    CHECK(!decoded.value);
}
TEST_CASE(BUSINESS_CODEC_reject_unknown_event_kind){
    auto bytes=encode_business_input(BusinessInput{KillRequested{},1,1}).bytes;
    bytes[4]=std::byte{99};
    const auto decoded=decode_business_input(bytes);
    CHECK_EQ(decoded.error,BusinessCodecError::UnknownEventKind);
    CHECK(!decoded.value);
}
TEST_CASE(BUSINESS_CODEC_reject_truncated){
    auto bytes=encode_business_input(BusinessInput{KillRequested{},1,1}).bytes;
    bytes.resize(10);
    const auto decoded=decode_business_input(bytes);
    CHECK_EQ(decoded.error,BusinessCodecError::TruncatedPayload);
    CHECK(!decoded.value);
}
TEST_CASE(BUSINESS_CODEC_reject_trailing_bytes){
    auto bytes=encode_business_input(BusinessInput{KillRequested{},1,1}).bytes;
    bytes.push_back(std::byte{0});
    const auto decoded=decode_business_input(bytes);
    CHECK_EQ(decoded.error,BusinessCodecError::TrailingBytes);
    CHECK(!decoded.value);
}
TEST_CASE(BUSINESS_CODEC_reject_invalid_length_and_enum){
    SubmitOrder value;
    value.intent={"","",day(20261206),Side::Buy,Offset::Open,4000,1};
    value.session={day(20261206),1,day(20261206)};
    auto bytes=encode_business_input(BusinessInput{value,1,1}).bytes;
    auto too_long=bytes;
    too_long[22]=std::byte{200};
    too_long[23]=std::byte{0};
    const auto length=decode_business_input(too_long);
    CHECK_EQ(length.error,BusinessCodecError::InvalidLength);
    auto bad_enum=bytes;
    bad_enum[30]=std::byte{7};
    const auto invalid=decode_business_input(bad_enum);
    CHECK_EQ(invalid.error,BusinessCodecError::InvalidEnum);
}
TEST_CASE(BUSINESS_CODEC_reject_invalid_decision_id){
    BusinessDecision value;
    value.event_seq=1;value.input_batch=1;value.input_last_sequence=1;
    value.result.command={1,1};value.result.order=oid(2);
    auto bytes=encode_business_decision(value).bytes;
    for(std::size_t i=66;i<74;++i)bytes[i]=std::byte{0};
    const auto decoded=decode_business_decision(bytes);
    CHECK_EQ(decoded.error,BusinessCodecError::InvalidField);
    CHECK(!decoded.value);
}
TEST_CASE(BUSINESS_CODEC_reject_limits){
    std::vector<std::byte> huge(business_journal_payload_max+1,std::byte{0});
    const auto payload=decode_business_input(huge);
    CHECK_EQ(payload.error,BusinessCodecError::LimitExceeded);
    std::vector<std::byte> marker(business_journal_marker_max+1,std::byte{0});
    const auto marker_result=decode_business_recovery_marker(marker);
    CHECK_EQ(marker_result.error,BusinessCodecError::LimitExceeded);
    const auto config=sample_config();
    auto encoded=encode_business_recovery_marker(BusinessRecoveryMarker{7,config,1,0,0,0,0,0}).bytes;
    encoded[48]=std::byte{0x70};encoded[49]=std::byte{0x11};encoded[50]=std::byte{0x01};encoded[51]=std::byte{0};
    const auto over=decode_business_recovery_marker(encoded);
    CHECK_EQ(over.error,BusinessCodecError::LimitExceeded);
}
TEST_CASE(BUSINESS_CODEC_reject_config_crc){
    const auto config=sample_config();
    auto bytes=encode_business_recovery_marker(BusinessRecoveryMarker{7,config,1,0,0,0,0,0}).bytes;
    bytes.back()=std::byte{static_cast<unsigned char>(std::to_integer<unsigned>(bytes.back())^0xFFU)};
    const auto decoded=decode_business_recovery_marker(bytes);
    CHECK_EQ(decoded.error,BusinessCodecError::IdentityMismatch);
    CHECK(!decoded.value);
}
TEST_CASE(BUSINESS_CODEC_stability_and_distinction){
    const BusinessInput first{KillRequested{},10,1};
    const BusinessInput second{KillRequested{},10,2};
    const BusinessInput third{KillRequested{},11,1};
    const auto a=encode_business_input(first);
    const auto b=encode_business_input(first);
    CHECK_EQ(a.error,BusinessCodecError::None);
    CHECK(a.bytes==b.bytes);
    CHECK(a.bytes!=encode_business_input(second).bytes);
    CHECK(a.bytes!=encode_business_input(third).bytes);
}
TEST_CASE(BUSINESS_CODEC_large_coverage_round_trip){
    ObserveFunds value;
    value.observation.account="acct";value.observation.day=day(20261206);
    value.observation.position_epoch=1;value.observation.snapshot_id=1;
    value.observation.origin=EvidenceOrigin::LocalFixture;value.observation.metadata=meta();
    for(std::uint64_t i=1;i<=business_journal_coverage_max;++i)
        value.observation.coverage.push_back({{1,i},CoverageStatus::Proven,static_cast<Money>(i),"d"});
    const BusinessInput input{value,1,1};
    const auto encoded=encode_business_input(input);
    CHECK_EQ(encoded.error,BusinessCodecError::None);
    const auto decoded=decode_business_input(encoded.bytes);
    CHECK_EQ(decoded.error,BusinessCodecError::None);
    if(decoded.value)CHECK(same_input(input,*decoded.value));
    for(int i=0;i<100;++i)CHECK_EQ(decode_business_input(encoded.bytes).error,BusinessCodecError::None);
}
