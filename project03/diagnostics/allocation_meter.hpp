#pragma once
#include <cstdint>
#include <iosfwd>

// Diagnostic executable only. Never add allocation_meter.cpp to p03_core,
// ordinary latency targets, tests or any production runtime target.
namespace p03::diagnostics::allocation {
struct Counters {
    std::uint64_t allocation_calls{},allocated_bytes{},failed_calls{},aligned_calls{},zero_size_calls{},deallocation_calls{};
    bool overflow{};
    bool operator==(const Counters&) const = default;
};
// Counts replaceable C++ allocation calls on the owning thread while active.
// Thread-affine: finish and destruction must occur on the constructing thread.
// Requested bytes are not allocator overhead, live heap, peak memory or RSS.
// Deallocations may free memory allocated before the scope; do not subtract
// counts or interpret a difference as leaked memory.
class Scope {
public:
    Scope() noexcept;
    ~Scope();
    Scope(const Scope&)=delete;
    Scope& operator=(const Scope&)=delete;
    Scope(Scope&&)=delete;
    Scope& operator=(Scope&&)=delete;
    [[nodiscard]] bool active() const noexcept;
    [[nodiscard]] Counters finish() noexcept;
private:
    Counters counters_;
};
// Narrow diagnostic self-test seams, not business allocation-failure controls.
void fail_next_for_test() noexcept;
[[nodiscard]] bool seed_active_counters_for_test(Counters) noexcept;
[[nodiscard]] bool run_allocation_meter_selftests(std::ostream&);
} // namespace p03::diagnostics::allocation
