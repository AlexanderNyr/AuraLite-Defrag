#pragma once
//
// Startup budget (P6-T01, R-087).
//
// Acceptance: the window is usable in <=2 s on the reference machine RH-1 and <=4 s on the
// minimum machine RH-3. "Usable" is defined here as *the first paint of the shell*, not
// process creation: the drive enumeration and the analysis that follow run on worker
// threads and must not delay that paint.
//
// The class is portable and deliberately dumb - it records milestones and compares the
// total against a budget. The window marks the four real stages; the test drives them with
// synthetic numbers to prove the comparison and the failure reporting are honest, and a
// Windows build prints the measured total so the criterion can be checked on real hardware
// instead of being asserted.
//
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace auralite {

// Reference hardware classes from the plan: RH-1 is the modern machine, RH-3 the minimum.
enum class StartupClass : std::uint8_t { ReferenceHw1, MinimumHw3 };

inline std::int64_t StartupBudgetMs(StartupClass kind) noexcept {
    return kind == StartupClass::ReferenceHw1 ? 2000 : 4000;
}

inline const char* StartupClassName(StartupClass kind) noexcept {
    return kind == StartupClass::ReferenceHw1 ? "RH-1" : "RH-3";
}

struct StartupStage {
    std::string name;
    std::int64_t atMs{0};   // milliseconds since the origin (process start of the shell)
    std::int64_t deltaMs{0}; // milliseconds since the previous stage
};

class StartupBudget {
public:
    // The four stages the shell marks. Anything slower than this list is a bug in the
    // window, not a slow machine.
    static constexpr const char* kStageAppStart = "app start";
    static constexpr const char* kStageWindowCreated = "window created";
    static constexpr const char* kStageControlsCreated = "controls created";
    static constexpr const char* kStageFirstPaint = "first paint";

    void Mark(std::string_view stage, std::int64_t atMs) {
        const std::int64_t previous = stages_.empty() ? 0 : stages_.back().atMs;
        stages_.push_back(StartupStage{std::string(stage), atMs, atMs - previous});
    }

    const std::vector<StartupStage>& Stages() const noexcept { return stages_; }
    bool Empty() const noexcept { return stages_.empty(); }

    // Time to the last milestone. With no milestones the total is zero, which is why the
    // window marks the start before it does any work.
    std::int64_t TotalMs() const noexcept { return stages_.empty() ? 0 : stages_.back().atMs; }

    // Milestones must arrive in order; a clock that went backwards would make every total
    // look good.
    bool Monotonic() const noexcept {
        std::int64_t previous = -1;
        for (const auto& stage : stages_) {
            if (stage.atMs < previous || stage.atMs < 0) return false;
            previous = stage.atMs;
        }
        return true;
    }

    bool WithinBudget(StartupClass kind) const noexcept { return TotalMs() <= StartupBudgetMs(kind); }

    // The slowest stage, for the log line: it says which milestone to attack first.
    const StartupStage* Slowest() const noexcept {
        const StartupStage* slowest = nullptr;
        for (const auto& stage : stages_) {
            if (slowest == nullptr || stage.deltaMs > slowest->deltaMs) slowest = &stage;
        }
        return slowest;
    }

    // "startup: app start 0 ms, window created 180 ms, controls created 260 ms, first paint
    // 640 ms; total 640 ms (RH-1 budget 2000 ms: OK)". The Windows build logs this once.
    std::string Summary() const {
        std::string out = "startup: ";
        for (std::size_t i = 0; i < stages_.size(); ++i) {
            if (i > 0) out += ", ";
            out += stages_[i].name + " " + std::to_string(stages_[i].atMs) + " ms";
        }
        if (stages_.empty()) out += "no milestones";
        out += "; total " + std::to_string(TotalMs()) + " ms (RH-1 budget " +
               std::to_string(StartupBudgetMs(StartupClass::ReferenceHw1)) + " ms: " +
               (WithinBudget(StartupClass::ReferenceHw1) ? "OK" : "OVER") + ", RH-3 budget " +
               std::to_string(StartupBudgetMs(StartupClass::MinimumHw3)) + " ms: " +
               (WithinBudget(StartupClass::MinimumHw3) ? "OK" : "OVER") + ")";
        return out;
    }

private:
    std::vector<StartupStage> stages_;
};

} // namespace auralite
