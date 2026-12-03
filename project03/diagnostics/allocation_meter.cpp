#include "allocation_meter.hpp"
#include <cstddef>
#include <cstdlib>
#include <limits>
#include <new>
#ifdef _WIN32
#include <malloc.h>
#endif

namespace {
using p03::diagnostics::allocation::Counters;
thread_local Counters* current_counters=nullptr;
thread_local bool fail_next=false;

void increment(std::uint64_t& value,std::uint64_t amount,Counters& counters) noexcept {
    if(amount>std::numeric_limits<std::uint64_t>::max()-value){
        value=std::numeric_limits<std::uint64_t>::max();counters.overflow=true;
    }else value+=amount;
}
void success(std::size_t requested,bool aligned) noexcept {
    static_assert(sizeof(std::size_t)<=sizeof(std::uint64_t));
    if(auto* c=current_counters){
        increment(c->allocation_calls,1,*c);
        increment(c->allocated_bytes,static_cast<std::uint64_t>(requested),*c);
        if(aligned)increment(c->aligned_calls,1,*c);
        if(requested==0)increment(c->zero_size_calls,1,*c);
    }
}
void failure() noexcept {if(auto* c=current_counters)increment(c->failed_calls,1,*c);}
void deallocation(void* pointer) noexcept {
    if(pointer && current_counters)increment(current_counters->deallocation_calls,1,*current_counters);
}
void* raw_allocate(std::size_t size,bool aligned,std::size_t alignment) noexcept {
    if(fail_next){fail_next=false;return nullptr;}
    if(!aligned)return std::malloc(size);
    const auto effective=alignment<sizeof(void*)?sizeof(void*):alignment;
#ifdef _WIN32
    return _aligned_malloc(size,effective);
#else
    void* result=nullptr;
    return posix_memalign(&result,effective,size)==0?result:nullptr;
#endif
}
void* allocate(std::size_t requested,bool aligned=false,std::size_t alignment=0){
    try{
        if(aligned && (alignment==0 || (alignment&(alignment-1))!=0))throw std::bad_alloc{};
        const std::size_t actual=requested==0?1:requested;
        for(;;){
            if(void* result=raw_allocate(actual,aligned,alignment)){success(requested,aligned);return result;}
            const auto handler=std::get_new_handler();
            if(!handler)throw std::bad_alloc{};
            handler(); // A returning handler permits retry; its own new calls count normally.
        }
    }catch(...){failure();throw;}
}
void release(void* pointer,bool aligned=false) noexcept {
    deallocation(pointer);
#ifdef _WIN32
    if(aligned){_aligned_free(pointer);return;}
#else
    (void)aligned;
#endif
    std::free(pointer);
}
} // namespace

namespace p03::diagnostics::allocation {
Scope::Scope() noexcept {if(!current_counters)current_counters=&counters_;}
Scope::~Scope(){if(current_counters==&counters_)current_counters=nullptr;}
bool Scope::active() const noexcept {return current_counters==&counters_;}
Counters Scope::finish() noexcept {
    if(current_counters==&counters_)current_counters=nullptr;
    return counters_;
}
void fail_next_for_test() noexcept {fail_next=true;}
bool seed_active_counters_for_test(Counters seed) noexcept {
    if(!current_counters)return false;
    *current_counters=seed;return true;
}
} // namespace p03::diagnostics::allocation

void* operator new(std::size_t size){return allocate(size);}
void* operator new[](std::size_t size){return allocate(size);}
void* operator new(std::size_t size,const std::nothrow_t&) noexcept {try{return allocate(size);}catch(...){return nullptr;}}
void* operator new[](std::size_t size,const std::nothrow_t&) noexcept {try{return allocate(size);}catch(...){return nullptr;}}
void* operator new(std::size_t size,std::align_val_t alignment){return allocate(size,true,static_cast<std::size_t>(alignment));}
void* operator new[](std::size_t size,std::align_val_t alignment){return allocate(size,true,static_cast<std::size_t>(alignment));}
void* operator new(std::size_t size,std::align_val_t alignment,const std::nothrow_t&) noexcept {
    try{return allocate(size,true,static_cast<std::size_t>(alignment));}catch(...){return nullptr;}
}
void* operator new[](std::size_t size,std::align_val_t alignment,const std::nothrow_t&) noexcept {
    try{return allocate(size,true,static_cast<std::size_t>(alignment));}catch(...){return nullptr;}
}
void operator delete(void* pointer) noexcept {release(pointer);}
void operator delete[](void* pointer) noexcept {release(pointer);}
void operator delete(void* pointer,std::size_t) noexcept {release(pointer);}
void operator delete[](void* pointer,std::size_t) noexcept {release(pointer);}
void operator delete(void* pointer,const std::nothrow_t&) noexcept {release(pointer);}
void operator delete[](void* pointer,const std::nothrow_t&) noexcept {release(pointer);}
void operator delete(void* pointer,std::align_val_t) noexcept {release(pointer,true);}
void operator delete[](void* pointer,std::align_val_t) noexcept {release(pointer,true);}
void operator delete(void* pointer,std::size_t,std::align_val_t) noexcept {release(pointer,true);}
void operator delete[](void* pointer,std::size_t,std::align_val_t) noexcept {release(pointer,true);}
void operator delete(void* pointer,std::align_val_t,const std::nothrow_t&) noexcept {release(pointer,true);}
void operator delete[](void* pointer,std::align_val_t,const std::nothrow_t&) noexcept {release(pointer,true);}
