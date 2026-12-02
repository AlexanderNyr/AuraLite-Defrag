#pragma once
//
// Process-wide counters for volume handles (P6-T12, R-055).
//
// The Demo mode acceptance criterion is "0 real volume handles opened", and a criterion
// that nothing counts is a wish. These two counters are incremented at the only two places
// in the product that construct a volume backend: `RealNtfsBackend` (which opens \\.\X:)
// and `EmulatorBackend` (which opens nothing). A test can therefore assert the number
// rather than the intention.
//
// Deliberately tiny and dependency-free: it sits at L0 so both the Win32 backend (L2) and
// the UI model (L6) can use it without breaking the layer rules in tools/check_layers.py.
//
#include <atomic>
#include <cstdint>

namespace auralite {

namespace handle_audit_detail {

struct Counters {
    std::atomic<std::uint64_t> real{0};
    std::atomic<std::uint64_t> simulated{0};
};

inline Counters& Get() noexcept {
    static Counters counters;
    return counters;
}

} // namespace handle_audit_detail

// Called by RealNtfsBackend's constructor, immediately before the volume handle is opened.
inline void NoteRealVolumeHandleOpen() noexcept {
    handle_audit_detail::Get().real.fetch_add(1, std::memory_order_relaxed);
}

// Called by EmulatorBackend's constructor. Nothing is opened; the counter exists so a test
// can tell "the demo ran the emulator" from "the demo did nothing at all".
inline void NoteSimulationVolumeOpen() noexcept {
    handle_audit_detail::Get().simulated.fetch_add(1, std::memory_order_relaxed);
}

inline std::uint64_t RealVolumeHandlesOpened() noexcept {
    return handle_audit_detail::Get().real.load(std::memory_order_relaxed);
}

inline std::uint64_t SimulatedVolumesOpened() noexcept {
    return handle_audit_detail::Get().simulated.load(std::memory_order_relaxed);
}

inline void ResetVolumeHandleAudit() noexcept {
    handle_audit_detail::Get().real.store(0, std::memory_order_relaxed);
    handle_audit_detail::Get().simulated.store(0, std::memory_order_relaxed);
}

} // namespace auralite
