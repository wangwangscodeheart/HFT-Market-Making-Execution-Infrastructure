#include "allocation_meter.hpp"
#include "../examples/json_output.hpp"
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <exception>
#include <limits>
#include <new>
#include <ostream>
#include <stdexcept>
#include <thread>

namespace p03::diagnostics::allocation {
namespace {
struct Check {
    std::uint64_t count{};
    void operator()(bool value){++count;if(!value)throw std::logic_error("allocation meter self-test assertion failed");}
};
Counters expected(std::uint64_t calls=0,std::uint64_t bytes=0,std::uint64_t failures=0,
    std::uint64_t aligned=0,std::uint64_t zero=0,std::uint64_t deletes=0){
    return {calls,bytes,failures,aligned,zero,deletes,false};
}
// Explicit function calls through volatile local pointers avoid relying on
// new-expression calls that an optimizing compiler is allowed to elide.
template<class Function> Function opaque(Function function) noexcept {Function volatile selected=function;return selected;}
void* scalar(std::size_t size){return opaque(static_cast<void*(*)(std::size_t)>(&::operator new))(size);}
void* array(std::size_t size){return opaque(static_cast<void*(*)(std::size_t)>(&::operator new[]))(size);}
void* scalar_nothrow(std::size_t size) noexcept {
    return opaque(static_cast<void*(*)(std::size_t,const std::nothrow_t&) noexcept>(&::operator new))(size,std::nothrow);
}
void* array_nothrow(std::size_t size) noexcept {
    return opaque(static_cast<void*(*)(std::size_t,const std::nothrow_t&) noexcept>(&::operator new[]))(size,std::nothrow);
}
void* aligned_scalar(std::size_t size,std::align_val_t align){
    return opaque(static_cast<void*(*)(std::size_t,std::align_val_t)>(&::operator new))(size,align);
}
void* aligned_array(std::size_t size,std::align_val_t align){
    return opaque(static_cast<void*(*)(std::size_t,std::align_val_t)>(&::operator new[]))(size,align);
}
void* aligned_scalar_nothrow(std::size_t size,std::align_val_t align) noexcept {
    return opaque(static_cast<void*(*)(std::size_t,std::align_val_t,const std::nothrow_t&) noexcept>(&::operator new))(size,align,std::nothrow);
}
void* aligned_array_nothrow(std::size_t size,std::align_val_t align) noexcept {
    return opaque(static_cast<void*(*)(std::size_t,std::align_val_t,const std::nothrow_t&) noexcept>(&::operator new[]))(size,align,std::nothrow);
}
void destroy_scalar(void* pointer) noexcept {opaque(static_cast<void(*)(void*) noexcept>(&::operator delete))(pointer);}
void destroy_array(void* pointer) noexcept {opaque(static_cast<void(*)(void*) noexcept>(&::operator delete[]))(pointer);}
void destroy_scalar_nothrow(void* pointer) noexcept {
    opaque(static_cast<void(*)(void*,const std::nothrow_t&) noexcept>(&::operator delete))(pointer,std::nothrow);
}
void destroy_array_nothrow(void* pointer) noexcept {
    opaque(static_cast<void(*)(void*,const std::nothrow_t&) noexcept>(&::operator delete[]))(pointer,std::nothrow);
}
void destroy_sized_scalar(void* pointer,std::size_t size) noexcept {
    opaque(static_cast<void(*)(void*,std::size_t) noexcept>(&::operator delete))(pointer,size);
}
void destroy_sized_array(void* pointer,std::size_t size) noexcept {
    opaque(static_cast<void(*)(void*,std::size_t) noexcept>(&::operator delete[]))(pointer,size);
}
void destroy_aligned_scalar(void* pointer,std::align_val_t align) noexcept {
    opaque(static_cast<void(*)(void*,std::align_val_t) noexcept>(&::operator delete))(pointer,align);
}
void destroy_aligned_array(void* pointer,std::align_val_t align) noexcept {
    opaque(static_cast<void(*)(void*,std::align_val_t) noexcept>(&::operator delete[]))(pointer,align);
}
void destroy_sized_aligned_scalar(void* pointer,std::size_t size,std::align_val_t align) noexcept {
    opaque(static_cast<void(*)(void*,std::size_t,std::align_val_t) noexcept>(&::operator delete))(pointer,size,align);
}
void destroy_sized_aligned_array(void* pointer,std::size_t size,std::align_val_t align) noexcept {
    opaque(static_cast<void(*)(void*,std::size_t,std::align_val_t) noexcept>(&::operator delete[]))(pointer,size,align);
}
void destroy_aligned_scalar_nothrow(void* pointer,std::align_val_t align) noexcept {
    opaque(static_cast<void(*)(void*,std::align_val_t,const std::nothrow_t&) noexcept>(&::operator delete))(pointer,align,std::nothrow);
}
void destroy_aligned_array_nothrow(void* pointer,std::align_val_t align) noexcept {
    opaque(static_cast<void(*)(void*,std::align_val_t,const std::nothrow_t&) noexcept>(&::operator delete[]))(pointer,align,std::nothrow);
}
constexpr auto align64=std::align_val_t{64},align128=std::align_val_t{128};
bool aligned_to(void* pointer,std::uintptr_t value){return pointer && reinterpret_cast<std::uintptr_t>(pointer)%value==0;}

void disabled_scope(Check& check){
    void* pointer=scalar(37);destroy_scalar(pointer);
    Scope scope;check(scope.active());const auto actual=scope.finish();check(actual==Counters{});
}
void scalar_request(Check& check){
    Scope scope;void* pointer=scalar(37);const auto actual=scope.finish();const bool present=pointer!=nullptr;destroy_scalar(pointer);
    check(present);check(actual==expected(1,37));
}
void array_request(Check& check){
    Scope scope;void* pointer=array(53);const auto actual=scope.finish();const bool present=pointer!=nullptr;destroy_array(pointer);
    check(present);check(actual==expected(1,53));
}
void nothrow_requests(Check& check){
    Scope scope;void* first=scalar_nothrow(43);void* second=array_nothrow(47);const auto actual=scope.finish();
    const bool present=first && second;destroy_scalar_nothrow(first);destroy_array_nothrow(second);
    check(present);check(actual==expected(2,90));
}
void aligned_requests(Check& check){
    Scope scope;void* first=aligned_scalar(65,align64);void* second=aligned_array(129,align128);const auto actual=scope.finish();
    const bool aligned=aligned_to(first,64) && aligned_to(second,128);
    destroy_aligned_scalar(first,align64);destroy_aligned_array(second,align128);
    check(aligned);check(actual==expected(2,194,0,2));
}
void aligned_nothrow_requests(Check& check){
    Scope scope;void* first=aligned_scalar_nothrow(97,align64);void* second=aligned_array_nothrow(161,align128);const auto actual=scope.finish();
    const bool aligned=aligned_to(first,64) && aligned_to(second,128);
    destroy_aligned_scalar_nothrow(first,align64);destroy_aligned_array_nothrow(second,align128);
    check(aligned);check(actual==expected(2,258,0,2));
}
void sized_deletes(Check& check){
    void* first=scalar(31);void* second=array(47);
    Scope scope;destroy_sized_scalar(first,31);destroy_sized_array(second,47);const auto actual=scope.finish();
    check(actual==expected(0,0,0,0,0,2));
}
void sized_aligned_deletes(Check& check){
    void* first=aligned_scalar(65,align64);void* second=aligned_array(129,align128);
    Scope scope;destroy_sized_aligned_scalar(first,65,align64);destroy_sized_aligned_array(second,129,align128);const auto actual=scope.finish();
    check(actual==expected(0,0,0,0,0,2));
}
void zero_size_requests(Check& check){
    Scope scope;
    const std::array<void*,8> pointers{scalar(0),array(0),scalar_nothrow(0),array_nothrow(0),
        aligned_scalar(0,align64),aligned_array(0,align128),aligned_scalar_nothrow(0,align64),aligned_array_nothrow(0,align128)};
    const auto actual=scope.finish();
    std::array<bool,8> present{};
    for(std::size_t index=0;index<pointers.size();++index)present[index]=pointers[index]!=nullptr;
    destroy_scalar(pointers[0]);destroy_array(pointers[1]);destroy_scalar_nothrow(pointers[2]);destroy_array_nothrow(pointers[3]);
    destroy_aligned_scalar(pointers[4],align64);destroy_aligned_array(pointers[5],align128);
    destroy_aligned_scalar_nothrow(pointers[6],align64);destroy_aligned_array_nothrow(pointers[7],align128);
    for(const auto value:present)check(value);
    check(actual==expected(8,0,0,4,8));
}
void null_deletes(Check& check){
    Scope scope;destroy_scalar(nullptr);destroy_array(nullptr);destroy_scalar_nothrow(nullptr);destroy_array_nothrow(nullptr);
    destroy_sized_scalar(nullptr,0);destroy_sized_array(nullptr,0);
    destroy_aligned_scalar(nullptr,align64);destroy_aligned_array(nullptr,align128);
    destroy_sized_aligned_scalar(nullptr,0,align64);destroy_sized_aligned_array(nullptr,0,align128);
    destroy_aligned_scalar_nothrow(nullptr,align64);destroy_aligned_array_nothrow(nullptr,align128);
    const auto actual=scope.finish();check(actual==Counters{});
}
void nested_scope_rejected(Check& check){
    Scope outer;bool rejected=false,outer_active=false;Counters nested;
    void* pointer=nullptr;
    {Scope inner;rejected=!inner.active();pointer=scalar(19);nested=inner.finish();outer_active=outer.active();}
    const auto actual=outer.finish();destroy_scalar(pointer);
    check(rejected && outer_active);check(nested==Counters{});check(actual==expected(1,19));
}
void finish_stops_counting(Check& check){
    Scope scope;void* first=scalar(23);const auto actual=scope.finish();void* second=scalar(29);
    const bool inactive=!scope.active();const auto repeated=scope.finish();destroy_scalar(first);destroy_scalar(second);
    check(inactive);check(actual==expected(1,23));check(repeated==actual);
}
void scope_destructor_disables(Check& check){
    void* pointer=nullptr;{Scope scope;pointer=scalar(17);} // No explicit finish on this path.
    void* second=scalar(29);Scope next;const auto actual=next.finish();destroy_scalar(pointer);destroy_scalar(second);
    check(actual==Counters{});
}
void thread_local_isolation(Check& check){
    std::atomic<bool> ready{false},go{false},done{false},worker_failed{false};Counters worker_counts;
    std::thread worker([&]{
        ready.store(true,std::memory_order_release);
        while(!go.load(std::memory_order_acquire))std::this_thread::yield();
        try{Scope worker_scope;void* pointer=scalar(61);destroy_scalar(pointer);worker_counts=worker_scope.finish();}
        catch(...){worker_failed.store(true,std::memory_order_release);}
        done.store(true,std::memory_order_release);
    });
    while(!ready.load(std::memory_order_acquire))std::this_thread::yield();
    Scope main_scope;go.store(true,std::memory_order_release);
    while(!done.load(std::memory_order_acquire))std::this_thread::yield();
    const auto main_counts=main_scope.finish();worker.join();
    check(!worker_failed.load(std::memory_order_acquire));check(main_counts==Counters{});check(worker_counts==expected(1,61,0,0,0,1));
}
void malloc_not_counted(Check& check){
    Scope scope;void* pointer=std::malloc(67);const bool present=pointer!=nullptr;std::free(pointer);const auto actual=scope.finish();
    check(present);check(actual==Counters{});
}
struct HandlerGuard {
    std::new_handler previous;
    explicit HandlerGuard(std::new_handler handler) noexcept:previous(std::set_new_handler(handler)){}
    ~HandlerGuard(){std::set_new_handler(previous);}
};
std::atomic<unsigned> handler_calls{};
void returning_handler(){handler_calls.fetch_add(1,std::memory_order_relaxed);}
struct HandlerFailure final:std::bad_alloc {const char* what() const noexcept override{return "synthetic new_handler failure";}};
void throwing_handler(){handler_calls.fetch_add(1,std::memory_order_relaxed);throw HandlerFailure{};}
void all_allocation_failure_forms(Check& check){
    HandlerGuard guard(nullptr);
    for(unsigned variant=0;variant<8;++variant){
        Scope scope;fail_next_for_test();bool caught=false;void* pointer=nullptr;
        try{
            switch(variant){
                case 0:pointer=scalar(17);break;case 1:pointer=array(18);break;
                case 2:pointer=scalar_nothrow(19);break;case 3:pointer=array_nothrow(20);break;
                case 4:pointer=aligned_scalar(21,align64);break;case 5:pointer=aligned_array(22,align128);break;
                case 6:pointer=aligned_scalar_nothrow(23,align64);break;case 7:pointer=aligned_array_nothrow(24,align128);break;
                default:break;
            }
        }catch(const std::bad_alloc&){caught=true;}
        const auto actual=scope.finish();
        check(pointer==nullptr);check(caught==(variant==0 || variant==1 || variant==4 || variant==5));check(actual==expected(0,0,1));
    }
}
void new_handler_retry(Check& check){
    handler_calls.store(0,std::memory_order_relaxed);HandlerGuard guard(returning_handler);
    Scope scope;fail_next_for_test();void* pointer=scalar(71);const auto actual=scope.finish();destroy_scalar(pointer);
    check(handler_calls.load(std::memory_order_relaxed)==1);check(actual==expected(1,71));
}
void new_handler_throw(Check& check){
    handler_calls.store(0,std::memory_order_relaxed);HandlerGuard guard(throwing_handler);
    Scope scope;fail_next_for_test();bool caught=false;
    try{(void)scalar(73);}catch(const HandlerFailure&){caught=true;}
    const auto actual=scope.finish();check(caught);check(handler_calls.load(std::memory_order_relaxed)==1);check(actual==expected(0,0,1));
}
void nothrow_handler_throw(Check& check){
    handler_calls.store(0,std::memory_order_relaxed);HandlerGuard guard(throwing_handler);
    Scope scope;fail_next_for_test();void* pointer=scalar_nothrow(79);const auto actual=scope.finish();
    check(pointer==nullptr);check(handler_calls.load(std::memory_order_relaxed)==1);check(actual==expected(0,0,1));
}
void counter_saturation(Check& check){
    HandlerGuard guard(nullptr);constexpr auto maximum=std::numeric_limits<std::uint64_t>::max();
    const Counters seed{maximum-1,maximum-1,maximum-1,maximum-1,maximum-1,maximum-1,false};
    Scope scope;const bool seeded=seed_active_counters_for_test(seed);
    void* first=aligned_scalar(2,align64);void* second=aligned_scalar(0,align64);void* third=scalar(0);
    destroy_aligned_scalar(first,align64);destroy_aligned_scalar(second,align64);destroy_scalar(third);
    fail_next_for_test();(void)scalar_nothrow(1);fail_next_for_test();(void)scalar_nothrow(1);
    const auto actual=scope.finish();
    check(seeded);check(actual==Counters{maximum,maximum,maximum,maximum,maximum,maximum,true});
}
struct Control {const char* name;void(*run)(Check&);};
constexpr std::array<Control,20> controls{{
    {"disabled_scope",disabled_scope},{"scalar_request",scalar_request},{"array_request",array_request},
    {"nothrow_requests",nothrow_requests},{"aligned_requests",aligned_requests},{"aligned_nothrow_requests",aligned_nothrow_requests},
    {"sized_deletes",sized_deletes},{"sized_aligned_deletes",sized_aligned_deletes},{"zero_size_requests",zero_size_requests},
    {"null_deletes",null_deletes},{"nested_scope_rejected",nested_scope_rejected},{"finish_stops_counting",finish_stops_counting},
    {"scope_destructor_disables",scope_destructor_disables},{"thread_local_isolation",thread_local_isolation},{"malloc_not_counted",malloc_not_counted},
    {"all_allocation_failure_forms",all_allocation_failure_forms},{"new_handler_retry",new_handler_retry},{"new_handler_throw",new_handler_throw},
    {"nothrow_handler_throw",nothrow_handler_throw},{"counter_saturation",counter_saturation}
}};
} // namespace

bool run_allocation_meter_selftests(std::ostream& output){
    Check check;std::array<std::uint64_t,controls.size()> checks{};std::array<bool,controls.size()> passed{};
    const char* failed_control="";const char* error="";bool success=true;
    // Preserve error text until after its exception object has left the handler.
    std::array<char,256> message{};
    for(std::size_t index=0;index<controls.size();++index){
        const auto before=check.count;
        try{controls[index].run(check);if(check.count==before)throw std::logic_error("control has no checks");passed[index]=true;}
        catch(const std::exception& exception){
            success=false;failed_control=controls[index].name;
            const char* text=exception.what();std::size_t n=0;
            while(text[n] && n+1<message.size()){message[n]=text[n];++n;}
            error=message.data();
        }catch(...){success=false;failed_control=controls[index].name;error="unknown self-test exception";}
        checks[index]=check.count-before;if(!success)break;
    }
    output<<"{\"schema\":\"p03.allocation-meter-selftest.v1\",\"passed\":"<<(success?"true":"false")
        <<",\"checks\":"<<check.count<<",\"control_count\":"<<controls.size()<<",\"controls\":[";
    for(std::size_t index=0;index<controls.size();++index){
        if(index)output<<',';output<<"{\"name\":";example::json_text(output,controls[index].name);
        output<<",\"passed\":"<<(passed[index]?"true":"false")<<",\"checks\":"<<checks[index]<<'}';
    }
    output<<']';if(!success){output<<",\"failed_control\":";example::json_text(output,failed_control);output<<",\"error\":";example::json_text(output,error);}
    output<<"}\n";return success && output.good();
}
} // namespace p03::diagnostics::allocation
