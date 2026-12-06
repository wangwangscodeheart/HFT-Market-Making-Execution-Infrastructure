#include "p03/business_journal_codec.hpp"
#include <bit>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <new>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>

namespace p03 {
namespace {
using Err=BusinessCodecError;
constexpr std::uint16_t schema_value=static_cast<std::uint16_t>(business_journal_schema_version);

struct Writer {
    std::vector<std::byte> bytes;
    Err error{Err::None};
    bool ok() const noexcept {return error==Err::None;}
    void fail(Err e){if(error==Err::None)error=e;}
    void u8(std::uint8_t value){
        if(!ok())return;
        bytes.push_back(std::byte{value});
    }
    void u16(std::uint16_t value){
        u8(static_cast<std::uint8_t>(value&0xFFU));
        u8(static_cast<std::uint8_t>((value>>8)&0xFFU));
    }
    void u32(std::uint32_t value){
        u16(static_cast<std::uint16_t>(value&0xFFFFU));
        u16(static_cast<std::uint16_t>((value>>16)&0xFFFFU));
    }
    void u64(std::uint64_t value){
        u32(static_cast<std::uint32_t>(value&0xFFFFFFFFULL));
        u32(static_cast<std::uint32_t>((value>>32)&0xFFFFFFFFULL));
    }
    void i32(std::int32_t value){u32(std::bit_cast<std::uint32_t>(value));}
    void i64(std::int64_t value){u64(std::bit_cast<std::uint64_t>(value));}
    void flag(bool value){u8(value?1U:0U);}
    void str(const std::string& value,std::size_t max=business_journal_string_max){
        if(!ok())return;
        if(value.size()>max || value.size()>0xFFFFU){fail(Err::InvalidLength);return;}
        u16(static_cast<std::uint16_t>(value.size()));
        for(char ch:value)u8(static_cast<std::uint8_t>(static_cast<unsigned char>(ch)));
    }
    void id(std::uint64_t instance,std::uint64_t serial){u64(instance);u64(serial);}
};

struct Reader {
    std::span<const std::byte> input;
    std::size_t position{};
    Err error{Err::None};
    bool ok() const noexcept {return error==Err::None;}
    void fail(Err e){if(error==Err::None)error=e;}
    std::size_t remaining() const noexcept {return input.size()-position;}
    std::uint8_t u8(){
        if(!ok())return 0;
        if(remaining()<1){fail(Err::TruncatedPayload);return 0;}
        return std::to_integer<std::uint8_t>(input[position++]);
    }
    std::uint16_t u16(){
        const auto a=static_cast<std::uint16_t>(u8());
        const auto b=static_cast<std::uint16_t>(u8());
        return static_cast<std::uint16_t>(a|static_cast<std::uint16_t>(b<<8));
    }
    std::uint32_t u32(){
        const auto a=static_cast<std::uint32_t>(u16());
        const auto b=static_cast<std::uint32_t>(u16());
        return a|(b<<16);
    }
    std::uint64_t u64(){
        const auto a=static_cast<std::uint64_t>(u32());
        const auto b=static_cast<std::uint64_t>(u32());
        return a|(b<<32);
    }
    std::int32_t i32(){return std::bit_cast<std::int32_t>(u32());}
    std::int64_t i64(){return std::bit_cast<std::int64_t>(u64());}
    bool flag(){
        const auto value=u8();
        if(!ok())return false;
        if(value>1U){fail(Err::InvalidField);return false;}
        return value!=0;
    }
    std::string str(std::size_t max=business_journal_string_max){
        if(!ok())return {};
        const auto length=u16();
        if(!ok())return {};
        if(length>max){fail(Err::InvalidLength);return {};}
        if(remaining()<length){fail(Err::TruncatedPayload);return {};}
        std::string value(length,'\0');
        for(std::size_t i=0;i<length;++i)
            value[i]=static_cast<char>(std::to_integer<unsigned char>(input[position++]));
        return value;
    }
    std::size_t count16(std::size_t max,std::size_t min_bytes){
        const auto count=u16();
        if(!ok())return 0;
        if(count>max){fail(Err::LimitExceeded);return 0;}
        if(min_bytes!=0 && count>remaining()/min_bytes){fail(Err::TruncatedPayload);return 0;}
        return count;
    }
    std::size_t count32(std::size_t max,std::size_t min_bytes){
        const auto count=u32();
        if(!ok())return 0;
        if(count>max){fail(Err::LimitExceeded);return 0;}
        if(min_bytes!=0 && count>remaining()/min_bytes){fail(Err::TruncatedPayload);return 0;}
        return count;
    }
    std::span<const std::byte> take(std::size_t count){
        if(!ok())return {};
        if(remaining()<count){fail(Err::TruncatedPayload);return {};}
        const auto result=input.subspan(position,count);
        position+=count;
        return result;
    }
    void finish(){
        if(ok() && remaining()!=0)fail(Err::TrailingBytes);
    }
    template<class E> E enum16(E max_value){
        const auto value=u16();
        if(!ok())return E{};
        if(value>static_cast<std::uint16_t>(max_value)){fail(Err::InvalidEnum);return E{};}
        return static_cast<E>(value);
    }
};

Err begin_record(Reader& reader,BusinessRecordKind expected){
    if(reader.input.size()>business_journal_payload_max)return Err::LimitExceeded;
    const auto schema=reader.u16();
    if(!reader.ok())return reader.error;
    if(schema!=schema_value)return Err::UnsupportedSchemaVersion;
    const auto kind=reader.u16();
    if(!reader.ok())return reader.error;
    if(kind!=static_cast<std::uint16_t>(expected))return Err::UnknownRecordType;
    return Err::None;
}
void write_record_header(Writer& writer,BusinessRecordKind kind){
    writer.u16(schema_value);
    writer.u16(static_cast<std::uint16_t>(kind));
}

void write_stamp(Writer& w,const EvidenceStamp& value){
    w.u16(static_cast<std::uint16_t>(value.origin));
    w.str(value.source);
    w.u64(value.epoch);
    w.flag(value.sequence.has_value());
    if(value.sequence)w.u64(*value.sequence);
    w.flag(value.comparable);
}
EvidenceStamp read_stamp(Reader& r){
    EvidenceStamp value;
    value.origin=r.enum16(EvidenceOrigin::LocalSimulator);
    value.source=r.str();
    value.epoch=r.u64();
    if(r.flag())value.sequence=r.u64();
    value.comparable=r.flag();
    return value;
}
void write_meta(Writer& w,const ObservationMetadata& value){
    w.str(value.source);w.str(value.profile);w.str(value.scope);w.str(value.currency);
    w.u64(value.request_begin);w.u64(value.response_end);
}
ObservationMetadata read_meta(Reader& r){
    ObservationMetadata value;
    value.source=r.str();value.profile=r.str();value.scope=r.str();value.currency=r.str();
    value.request_begin=r.u64();value.response_end=r.u64();
    return value;
}
void write_header(Writer& w,const EvidenceHeader& value){
    w.id(value.order.instance,value.order.serial);
    w.str(value.account);
    w.i32(value.day.ymd);
    write_stamp(w,value.stamp);
}
EvidenceHeader read_header(Reader& r){
    EvidenceHeader value;
    value.order={r.u64(),r.u64()};
    value.account=r.str();
    value.day.ymd=r.i32();
    value.stamp=read_stamp(r);
    return value;
}
void write_trade(Writer& w,const Trade& value){
    w.str(value.key.account);
    w.i32(value.key.day.ymd);
    w.str(value.key.exchange);
    w.str(value.key.scope);
    w.str(value.key.trade_id);
    w.id(value.order.instance,value.order.serial);
    w.str(value.instrument);
    w.u16(static_cast<std::uint16_t>(value.side));
    w.u16(static_cast<std::uint16_t>(value.offset));
    w.i64(value.quantity);
    w.i64(value.price);
}
Trade read_trade(Reader& r){
    Trade value;
    value.key.account=r.str();
    value.key.day.ymd=r.i32();
    value.key.exchange=r.str();
    value.key.scope=r.str();
    value.key.trade_id=r.str();
    value.order={r.u64(),r.u64()};
    value.instrument=r.str();
    value.side=r.enum16(Side::Sell);
    value.offset=r.enum16(Offset::CloseYesterday);
    value.quantity=r.i64();
    value.price=r.i64();
    return value;
}
void write_scope(Writer& w,const BusinessScope& value){
    w.str(value.account);
    w.str(value.contract.exchange);
    w.str(value.contract.instrument);
    w.i32(value.day.ymd);
    w.u64(value.position_epoch);
}
BusinessScope read_scope(Reader& r){
    BusinessScope value;
    value.account=r.str();
    value.contract.exchange=r.str();
    value.contract.instrument=r.str();
    value.day.ymd=r.i32();
    value.position_epoch=r.u64();
    return value;
}
void write_fault(Writer& w,const RuntimeFaultState& value){
    w.u32(value.reasons);w.u64(value.latch_version);w.u64(value.loss_generation);
}
RuntimeFaultState read_fault(Reader& r){
    RuntimeFaultState value;
    value.reasons=r.u32();value.latch_version=r.u64();value.loss_generation=r.u64();
    return value;
}
void write_amount(Writer& w,const Money& value){w.i64(value);}

std::uint16_t kind_of(const BusinessEvent& event){
    return std::visit([](const auto& x)->std::uint16_t{
        using T=std::decay_t<decltype(x)>;
        if constexpr(std::is_same_v<T,SubmitOrder>)return 1;
        else if constexpr(std::is_same_v<T,ReferenceMark>)return 2;
        else if constexpr(std::is_same_v<T,WorkingReport>)return 3;
        else if constexpr(std::is_same_v<T,CumulativeReport>)return 4;
        else if constexpr(std::is_same_v<T,TerminalReport>)return 5;
        else if constexpr(std::is_same_v<T,TradeReport>)return 6;
        else if constexpr(std::is_same_v<T,RequestCancel>)return 7;
        else if constexpr(std::is_same_v<T,CancelReport>)return 8;
        else if constexpr(std::is_same_v<T,OrderTimeout>)return 9;
        else if constexpr(std::is_same_v<T,KillRequested>)return 10;
        else if constexpr(std::is_same_v<T,DayBoundary>)return 11;
        else if constexpr(std::is_same_v<T,ObservePosition>)return 12;
        else if constexpr(std::is_same_v<T,ObserveSettlement>)return 13;
        else if constexpr(std::is_same_v<T,ObserveFunds>)return 14;
        else if constexpr(std::is_same_v<T,RequestFutureOperation>)return 15;
        else return 16;
    },event);
}
void write_event(Writer& w,const BusinessEvent& event){
    std::visit([&](const auto& x){
        using T=std::decay_t<decltype(x)>;
        if constexpr(std::is_same_v<T,SubmitOrder>){
            w.str(x.intent.account);w.str(x.intent.instrument);w.i32(x.intent.day.ymd);
            w.u16(static_cast<std::uint16_t>(x.intent.side));
            w.u16(static_cast<std::uint16_t>(x.intent.offset));
            w.i64(x.intent.price);w.i64(x.intent.quantity);
            w.i32(x.session.civil_date.ymd);w.i32(x.session.second);w.i32(x.session.trading_day.ymd);
            w.flag(x.client_id.has_value());
            if(x.client_id){w.str(x.client_id->producer);w.str(x.client_id->value);}
            w.flag(x.strategy.has_value());
            if(x.strategy)w.str(x.strategy->value);
        }else if constexpr(std::is_same_v<T,ReferenceMark>){
            w.i64(x.price);
        }else if constexpr(std::is_same_v<T,WorkingReport>){
            write_header(w,x.header);
        }else if constexpr(std::is_same_v<T,CumulativeReport>){
            write_header(w,x.header);w.i64(x.quantity);
        }else if constexpr(std::is_same_v<T,TerminalReport>){
            write_header(w,x.header);
            w.u16(static_cast<std::uint16_t>(x.proof.kind));
            w.flag(x.proof.exact_quantity.has_value());
            if(x.proof.exact_quantity)w.i64(*x.proof.exact_quantity);
        }else if constexpr(std::is_same_v<T,TradeReport>){
            write_trade(w,x.trade);write_stamp(w,x.stamp);
            w.u16(static_cast<std::uint16_t>(x.channel));
        }else if constexpr(std::is_same_v<T,RequestCancel> || std::is_same_v<T,OrderTimeout>){
            w.id(x.order.instance,x.order.serial);
        }else if constexpr(std::is_same_v<T,CancelReport>){
            write_header(w,x.header);w.id(x.action.instance,x.action.serial);
            w.u16(static_cast<std::uint16_t>(x.state));
        }else if constexpr(std::is_same_v<T,KillRequested>){
        }else if constexpr(std::is_same_v<T,DayBoundary>){
            w.i32(x.next_day.ymd);
        }else if constexpr(std::is_same_v<T,ObservePosition>){
            const auto& o=x.observation;
            w.i32(o.day.ymd);w.u64(o.observation_id);
            for(const auto q:o.reported)w.i64(q);
            w.str(o.account);w.str(o.instrument);
            w.u16(static_cast<std::uint16_t>(o.origin));
            write_meta(w,o.metadata);w.str(o.shape);
        }else if constexpr(std::is_same_v<T,ObserveSettlement>){
            const auto& o=x.observation;
            w.i32(o.day.ymd);w.u64(o.record_id);w.i64(o.reported_total);w.str(o.account);
            w.u16(static_cast<std::uint16_t>(o.origin));write_meta(w,o.metadata);
        }else if constexpr(std::is_same_v<T,ObserveFunds>){
            const auto& o=x.observation;
            w.str(o.account);w.i32(o.day.ymd);w.u64(o.position_epoch);w.u64(o.snapshot_id);
            w.i64(o.external_available);w.u16(static_cast<std::uint16_t>(o.origin));
            if(o.coverage.size()>business_journal_coverage_max){w.fail(Err::LimitExceeded);return;}
            w.u16(static_cast<std::uint16_t>(o.coverage.size()));
            for(const auto& proof:o.coverage){
                w.id(proof.resource.instance,proof.resource.serial);
                w.u16(static_cast<std::uint16_t>(proof.status));
                write_amount(w,proof.amount);
                w.str(proof.external_deduction_id);
            }
            write_meta(w,o.metadata);
        }else if constexpr(std::is_same_v<T,RequestFutureOperation>){
            w.u16(static_cast<std::uint16_t>(x.operation));
        }else if constexpr(std::is_same_v<T,LocalRuntimeFault>){
            write_scope(w,x.scope);w.u64(x.instance);write_fault(w,x.fault);
        }
    },event);
}
BusinessEvent read_event(Reader& r,std::uint16_t kind){
    switch(kind){
        case 1:{
            SubmitOrder x;
            x.intent.account=r.str();x.intent.instrument=r.str();x.intent.day.ymd=r.i32();
            x.intent.side=r.enum16(Side::Sell);x.intent.offset=r.enum16(Offset::CloseYesterday);
            x.intent.price=r.i64();x.intent.quantity=r.i64();
            x.session.civil_date.ymd=r.i32();x.session.second=r.i32();x.session.trading_day.ymd=r.i32();
            if(r.flag())x.client_id=ClientOrderId{r.str(),r.str()};
            if(r.flag())x.strategy=StrategyId{r.str()};
            return x;
        }
        case 2:{ReferenceMark x;x.price=r.i64();return x;}
        case 3:{WorkingReport x;x.header=read_header(r);return x;}
        case 4:{CumulativeReport x;x.header=read_header(r);x.quantity=r.i64();return x;}
        case 5:{
            TerminalReport x;x.header=read_header(r);
            x.proof.kind=r.enum16(TerminalKind::NotSent);
            if(r.flag())x.proof.exact_quantity=r.i64();
            return x;
        }
        case 6:{TradeReport x;x.trade=read_trade(r);x.stamp=read_stamp(r);x.channel=r.enum16(Channel::Query);return x;}
        case 7:{RequestCancel x;x.order={r.u64(),r.u64()};return x;}
        case 8:{CancelReport x;x.header=read_header(r);x.action={r.u64(),r.u64()};x.state=r.enum16(CancelState::Unknown);return x;}
        case 9:{OrderTimeout x;x.order={r.u64(),r.u64()};return x;}
        case 10:return KillRequested{};
        case 11:{DayBoundary x;x.next_day.ymd=r.i32();return x;}
        case 12:{
            ObservePosition x;auto& o=x.observation;
            o.day.ymd=r.i32();o.observation_id=r.u64();
            for(std::size_t i=0;i<o.reported.size();++i)o.reported[i]=r.i64();
            o.account=r.str();o.instrument=r.str();o.origin=r.enum16(EvidenceOrigin::LocalSimulator);
            o.metadata=read_meta(r);o.shape=r.str();
            return x;
        }
        case 13:{
            ObserveSettlement x;auto& o=x.observation;
            o.day.ymd=r.i32();o.record_id=r.u64();o.reported_total=r.i64();o.account=r.str();
            o.origin=r.enum16(EvidenceOrigin::LocalSimulator);o.metadata=read_meta(r);
            return x;
        }
        case 14:{
            ObserveFunds x;auto& o=x.observation;
            o.account=r.str();o.day.ymd=r.i32();o.position_epoch=r.u64();o.snapshot_id=r.u64();
            o.external_available=r.i64();o.origin=r.enum16(EvidenceOrigin::LocalSimulator);
            const auto count=r.count16(business_journal_coverage_max,28);
            if(!r.ok())return SubmitOrder{};
            o.coverage.reserve(count);
            for(std::size_t i=0;i<count;++i){
                CoverageProof proof;
                proof.resource={r.u64(),r.u64()};
                proof.status=r.enum16(CoverageStatus::Excluded);
                proof.amount=r.i64();
                proof.external_deduction_id=r.str();
                o.coverage.push_back(std::move(proof));
            }
            o.metadata=read_meta(r);
            return x;
        }
        case 15:{RequestFutureOperation x;x.operation=r.enum16(FutureOperation::Reactivate);return x;}
        case 16:{LocalRuntimeFault x;x.scope=read_scope(r);x.instance=r.u64();x.fault=read_fault(r);return x;}
        default:r.fail(Err::UnknownEventKind);return SubmitOrder{};
    }
}

void write_config(Writer& w,const CoreConfig& c){
    w.u64(c.instance);w.u64(c.next_order);
    w.str(c.contract.instrument);w.str(c.contract.product);w.str(c.contract.exchange);w.str(c.contract.version);
    w.i32(c.contract.day.ymd);w.i64(c.contract.low);w.i64(c.contract.high);w.i64(c.contract.tick_step);
    w.i64(c.contract.min_lots);w.i64(c.contract.max_lots);w.i64(c.contract.lot_step);
    w.flag(c.contract.synthetic_fixture);
    w.str(c.calendar.version());
    const auto& windows=c.calendar.windows();
    if(windows.size()>business_journal_calendar_windows_max){w.fail(Err::LimitExceeded);return;}
    w.u16(static_cast<std::uint16_t>(windows.size()));
    for(const auto& window:windows){
        w.i32(window.civil_date.ymd);w.i32(window.begin_second);w.i32(window.end_second);
        w.i32(window.trading_day.ymd);
    }
    w.str(c.anchor.account);w.str(c.anchor.instrument);w.i32(c.anchor.day.ymd);w.u64(c.anchor.epoch);
    w.str(c.anchor.trade_coverage);
    for(const auto q:c.anchor.booked)w.i64(q);
    w.i64(c.risk.max_order);w.i64(c.risk.max_abs_net);w.i64(c.risk.max_gross);
    w.i64(c.risk.local_funds);w.i64(c.risk.safety_buffer);w.i64(c.risk.opening_margin_per_lot);
    w.i64(c.risk.fee_per_lot);w.i64(c.risk.anchor_margin);w.i64(c.risk.max_deviation);
    w.u64(c.risk.max_mark_age);w.u64(static_cast<std::uint64_t>(c.risk.order_rate));
    w.u64(c.risk.rate_window);
    w.u64(static_cast<std::uint64_t>(c.capacity.orders));
    w.u64(static_cast<std::uint64_t>(c.capacity.trades));
    w.u64(static_cast<std::uint64_t>(c.capacity.quarantine));
    w.u64(static_cast<std::uint64_t>(c.capacity.observations));
    w.u64(static_cast<std::uint64_t>(c.capacity.evidence_streams_per_order));
    w.u64(static_cast<std::uint64_t>(c.capacity.cancel_actions_per_order));
    w.str(c.strategy.value);
    w.u16(static_cast<std::uint16_t>(c.trade_evidence_mode));
}
std::size_t checked_size(Reader& r){
    const auto value=r.u64();
    if(!r.ok())return 0;
    if(value>static_cast<std::uint64_t>(std::numeric_limits<std::size_t>::max())){
        r.fail(Err::InvalidField);
        return 0;
    }
    return static_cast<std::size_t>(value);
}
std::optional<CoreConfig> read_config(Reader& r){
    if(!r.ok())return std::nullopt;
    const auto instance=r.u64();
    const auto next_order=r.u64();
    Contract contract;
    contract.instrument=r.str();contract.product=r.str();contract.exchange=r.str();contract.version=r.str();
    contract.day.ymd=r.i32();contract.low=r.i64();contract.high=r.i64();contract.tick_step=r.i64();
    contract.min_lots=r.i64();contract.max_lots=r.i64();contract.lot_step=r.i64();
    contract.synthetic_fixture=r.flag();
    const auto calendar_version=r.str();
    const auto window_count=r.count16(business_journal_calendar_windows_max,16);
    if(!r.ok())return std::nullopt;
    std::vector<SessionWindow> windows;
    windows.reserve(window_count);
    for(std::size_t i=0;i<window_count;++i){
        SessionWindow window;
        window.civil_date.ymd=r.i32();window.begin_second=r.i32();window.end_second=r.i32();
        window.trading_day.ymd=r.i32();
        windows.push_back(window);
    }
    PositionAnchor anchor;
    anchor.account=r.str();anchor.instrument=r.str();anchor.day.ymd=r.i32();anchor.epoch=r.u64();
    anchor.trade_coverage=r.str();
    for(std::size_t i=0;i<anchor.booked.size();++i)anchor.booked[i]=r.i64();
    RiskLimits risk;
    risk.max_order=r.i64();risk.max_abs_net=r.i64();risk.max_gross=r.i64();
    risk.local_funds=r.i64();risk.safety_buffer=r.i64();risk.opening_margin_per_lot=r.i64();
    risk.fee_per_lot=r.i64();risk.anchor_margin=r.i64();risk.max_deviation=r.i64();
    risk.max_mark_age=r.u64();risk.order_rate=checked_size(r);risk.rate_window=r.u64();
    CapacityLimits capacity;
    capacity.orders=checked_size(r);capacity.trades=checked_size(r);
    capacity.quarantine=checked_size(r);capacity.observations=checked_size(r);
    capacity.evidence_streams_per_order=checked_size(r);
    capacity.cancel_actions_per_order=checked_size(r);
    StrategyId strategy;
    strategy.value=r.str();
    const auto mode=r.enum16(TradeEvidenceMode::Simulator);
    if(!r.ok())return std::nullopt;
    try{
        TradingCalendar calendar(calendar_version,std::move(windows));
        return CoreConfig{instance,next_order,std::move(contract),std::move(calendar),
            std::move(anchor),risk,capacity,std::move(strategy),mode};
    }catch(const std::invalid_argument&){
        r.fail(Err::InvalidField);
        return std::nullopt;
    }
}
template<class F> BusinessEncodeResult run_encode(F&& encode,std::size_t limit){
    BusinessEncodeResult result;
    try{
        Writer writer;
        encode(writer);
        if(!writer.ok()){result.error=writer.error;return result;}
        if(writer.bytes.size()>limit){result.error=Err::LimitExceeded;return result;}
        result.bytes=std::move(writer.bytes);
    }catch(const std::bad_alloc&){result.error=Err::AllocationFailure;}
    catch(const std::length_error&){result.error=Err::AllocationFailure;}
    return result;
}
template<class R,class F> R run_decode(std::span<const std::byte> bytes,std::size_t limit,F&& decode){
    R result;
    if(bytes.size()>limit){result.error=Err::LimitExceeded;return result;}
    try{
        Reader reader{bytes};
        result.error=decode(reader,result);
        if(result.error==Err::None)result.error=reader.error;
        if(result.error!=Err::None)result.value.reset();
    }catch(const std::bad_alloc&){result.error=Err::AllocationFailure;result.value.reset();}
    catch(const std::length_error&){result.error=Err::AllocationFailure;result.value.reset();}
    catch(const std::invalid_argument&){result.error=Err::InvalidField;result.value.reset();}
    return result;
}
}
BusinessEncodeResult encode_business_config(const CoreConfig& config){
    return run_encode([&](Writer& w){write_config(w,config);},business_journal_marker_max);
}
BusinessConfigDecodeResult decode_business_config(std::span<const std::byte> bytes){
    BusinessConfigDecodeResult result;
    if(bytes.size()>business_journal_marker_max){result.error=Err::LimitExceeded;return result;}
    try{
        Reader reader{bytes};
        result.value=read_config(reader);
        reader.finish();
        if(!reader.ok()){result.value.reset();result.error=reader.error;}
    }catch(const std::bad_alloc&){result.error=Err::AllocationFailure;}
    catch(const std::length_error&){result.error=Err::AllocationFailure;}
    catch(const std::invalid_argument&){result.error=Err::InvalidField;}
    return result;
}
std::uint32_t business_config_crc32(const CoreConfig& config) noexcept {
    try{
        const auto encoded=encode_business_config(config);
        if(encoded.error!=Err::None)return 0;
        return journal_crc32(std::span<const std::byte>(encoded.bytes.data(),encoded.bytes.size()));
    }catch(...){return 0;}
}
BusinessEncodeResult encode_business_input(const BusinessInput& input){
    return run_encode([&](Writer& w){
        write_record_header(w,BusinessRecordKind::TxInput);
        w.u16(kind_of(input.event));
        w.u64(input.event_seq);
        w.u64(input.logical_time);
        write_event(w,input.event);
    },business_journal_payload_max);
}
BusinessInputDecodeResult decode_business_input(std::span<const std::byte> bytes){
    return run_decode<BusinessInputDecodeResult>(bytes,business_journal_payload_max,
        [](Reader& r,BusinessInputDecodeResult& result){
            const auto header=begin_record(r,BusinessRecordKind::TxInput);
            if(header!=Err::None)return header;
            const auto kind=r.u16();
            if(!r.ok())return r.error;
            if(kind<1U || kind>16U)return Err::UnknownEventKind;
            result.value.emplace();
            auto& value=*result.value;
            value.event_seq=r.u64();
            value.logical_time=r.u64();
            value.event=read_event(r,kind);
            r.finish();
            return r.error;
        });
}
BusinessEncodeResult encode_business_decision(const BusinessDecision& decision){
    return run_encode([&](Writer& w){
        write_record_header(w,BusinessRecordKind::TxDecision);
        w.u64(decision.event_seq);
        w.u64(decision.input_batch);
        w.u64(decision.input_last_sequence);
        w.u16(static_cast<std::uint16_t>(decision.result.error));
        w.flag(decision.result.applied);
        w.u16(static_cast<std::uint16_t>(decision.result.admission));
        w.id(decision.result.command.instance,decision.result.command.serial);
        w.u64(decision.result.core_sequence);
        w.u64(decision.result.ingress_sequence);
        w.flag(decision.result.order.has_value());
        if(decision.result.order){
            if(!decision.result.order->valid()){w.fail(Err::InvalidField);return;}
            w.id(decision.result.order->instance,decision.result.order->serial);
        }
        w.flag(decision.result.cancel.has_value());
        if(decision.result.cancel){
            if(!decision.result.cancel->valid()){w.fail(Err::InvalidField);return;}
            w.id(decision.result.cancel->instance,decision.result.cancel->serial);
        }
    },business_journal_payload_max);
}
BusinessDecisionDecodeResult decode_business_decision(std::span<const std::byte> bytes){
    return run_decode<BusinessDecisionDecodeResult>(bytes,business_journal_payload_max,
        [](Reader& r,BusinessDecisionDecodeResult& result){
            const auto header=begin_record(r,BusinessRecordKind::TxDecision);
            if(header!=Err::None)return header;
            result.value.emplace();
            auto& value=*result.value;
            value.event_seq=r.u64();
            value.input_batch=r.u64();
            value.input_last_sequence=r.u64();
            value.result.error=r.enum16(Error::OutOfOrderTime);
            value.result.applied=r.flag();
            value.result.admission=r.enum16(InputAdmission::RejectedEvidenceFact);
            value.result.command={r.u64(),r.u64()};
            value.result.core_sequence=r.u64();
            value.result.ingress_sequence=r.u64();
            if(r.flag()){
                OrderId order{r.u64(),r.u64()};
                if(!order.valid())return Err::InvalidField;
                value.result.order=order;
            }
            if(r.flag()){
                CancelActionId cancel{r.u64(),r.u64()};
                if(!cancel.valid())return Err::InvalidField;
                value.result.cancel=cancel;
            }
            r.finish();
            return r.error;
        });
}
BusinessEncodeResult encode_business_state_digest(const BusinessStateDigest& digest){
    return run_encode([&](Writer& w){
        write_record_header(w,BusinessRecordKind::StateDigest);
        w.u64(digest.through_event_seq);
        w.u64(digest.core_sequence);
        w.u32(digest.canonical_crc32);
        w.u64(digest.canonical_size);
        w.u32(digest.config_digest);
        w.i32(digest.trading_day.ymd);
        w.u64(digest.anchor_epoch);
    },business_journal_payload_max);
}
BusinessStateDigestDecodeResult decode_business_state_digest(std::span<const std::byte> bytes){
    return run_decode<BusinessStateDigestDecodeResult>(bytes,business_journal_payload_max,
        [](Reader& r,BusinessStateDigestDecodeResult& result){
            const auto header=begin_record(r,BusinessRecordKind::StateDigest);
            if(header!=Err::None)return header;
            result.value.emplace();
            auto& value=*result.value;
            value.through_event_seq=r.u64();
            value.core_sequence=r.u64();
            value.canonical_crc32=r.u32();
            value.canonical_size=r.u64();
            value.config_digest=r.u32();
            value.trading_day.ymd=r.i32();
            value.anchor_epoch=r.u64();
            r.finish();
            return r.error;
        });
}
BusinessEncodeResult encode_business_recovery_marker(const BusinessRecoveryMarker& marker){
    return run_encode([&](Writer& w){
        const auto config=encode_business_config(marker.config);
        if(config.error!=Err::None){w.fail(config.error);return;}
        const auto config_crc=journal_crc32(std::span<const std::byte>(config.bytes.data(),config.bytes.size()));
        write_record_header(w,BusinessRecordKind::RecoveryMarker);
        w.u64(marker.run_id);
        w.u64(marker.initial_event_seq);
        w.u32(marker.initial_canonical_crc32);
        w.u64(marker.recovery_epoch);
        w.u64(marker.loss_generation);
        w.u64(marker.latch_version);
        w.u32(static_cast<std::uint32_t>(config.bytes.size()));
        w.bytes.insert(w.bytes.end(),config.bytes.begin(),config.bytes.end());
        w.u32(config_crc);
    },business_journal_marker_max);
}
BusinessRecoveryMarkerDecodeResult decode_business_recovery_marker(std::span<const std::byte> bytes){
    BusinessRecoveryMarkerDecodeResult result;
    if(bytes.size()>business_journal_marker_max){result.error=Err::LimitExceeded;return result;}
    try{
        Reader r{bytes};
        const auto header=begin_record(r,BusinessRecordKind::RecoveryMarker);
        if(header!=Err::None){result.error=header;return result;}
        const auto run_id=r.u64();
        const auto initial_event_seq=r.u64();
        const auto initial_crc=r.u32();
        const auto recovery_epoch=r.u64();
        const auto loss_generation=r.u64();
        const auto latch_version=r.u64();
        const auto config_length=r.u32();
        if(!r.ok()){result.error=r.error;return result;}
        if(config_length>business_journal_marker_max || config_length>r.remaining()){
            result.error=config_length>business_journal_marker_max?Err::LimitExceeded:Err::TruncatedPayload;
            return result;
        }
        const auto config_bytes=r.take(config_length);
        const auto digest=r.u32();
        if(!r.ok()){result.error=r.error;return result;}
        r.finish();
        if(!r.ok()){result.error=r.error;return result;}
        const auto actual=journal_crc32(config_bytes);
        if(actual!=digest){result.error=Err::IdentityMismatch;return result;}
        const auto config=decode_business_config(config_bytes);
        if(config.error!=Err::None){result.error=config.error;return result;}
        if(!config.value){result.error=Err::InvalidField;return result;}
        BusinessRecoveryMarker marker{run_id,*config.value,initial_event_seq,initial_crc,digest,
            recovery_epoch,loss_generation,latch_version};
        result.value=std::move(marker);
    }catch(const std::bad_alloc&){result.error=Err::AllocationFailure;}
    catch(const std::length_error&){result.error=Err::AllocationFailure;}
    catch(const std::invalid_argument&){result.error=Err::InvalidField;}
    return result;
}
} // namespace p03
