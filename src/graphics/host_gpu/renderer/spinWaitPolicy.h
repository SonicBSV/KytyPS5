#ifndef EMULATOR_SRC_GRAPHICS_HOST_GPU_RENDERER_SPINWAITPOLICY_H_
#define EMULATOR_SRC_GRAPHICS_HOST_GPU_RENDERER_SPINWAITPOLICY_H_

#include <algorithm>
#include <cstdint>

#if defined(_MSC_VER)
#include <intrin.h>
#elif defined(__x86_64__)
#include <xmmintrin.h>
#endif

namespace Libs::Graphics {

inline constexpr uint32_t kSpinInitialNs  = 32'000;
inline constexpr uint32_t kSpinMaxNs      = 96'000;
inline constexpr uint32_t kSpinStepNs     = 8'000;
inline constexpr uint32_t kSpinProbeNs    = 16'000;
inline constexpr uint32_t kSpinProbeEvery = 8;

struct SpinWaitState {
	uint32_t budget_ns     = kSpinInitialNs;
	uint32_t probe_counter = 0;
};

// Short GPU waits avoid a futex sleep/wake; when the GPU is genuinely busy the budget halves
// to zero and only one call in kSpinProbeEvery pays a small re-arming probe. BeginSpinWait
// advances the call counter even for zero-budget calls, which do not call FinishSpinWait.
[[nodiscard]] constexpr uint32_t BeginSpinWait(SpinWaitState& state) noexcept {
	const uint32_t budget =
	    state.budget_ns != 0
	        ? std::min(state.budget_ns, kSpinMaxNs)
	        : (state.probe_counter % kSpinProbeEvery == 0 ? kSpinProbeNs : 0u);
	++state.probe_counter;
	return budget;
}

constexpr void FinishSpinWait(SpinWaitState& state, uint32_t spent_budget_ns,
                              bool completed_in_spin) noexcept {
	if (spent_budget_ns == 0) {
		return;
	}
	const bool collapsed_probe = state.budget_ns == 0;
	if (completed_in_spin) {
		state.budget_ns =
		    std::min(kSpinMaxNs, std::max(spent_budget_ns, kSpinProbeNs) + kSpinStepNs);
	} else {
		// A failed probe from the collapsed state stays collapsed instead of starting a new
		// halving cascade on every eighth call.
		state.budget_ns = collapsed_probe ? 0u : spent_budget_ns / 2u;
	}
}

inline void SpinCpuRelax() noexcept {
#if defined(__x86_64__) || defined(_M_X64)
	_mm_pause();
#elif defined(_M_ARM64)
	__yield();
#elif defined(__aarch64__)
	asm volatile("yield");
#endif
}

} // namespace Libs::Graphics

#endif // EMULATOR_SRC_GRAPHICS_HOST_GPU_RENDERER_SPINWAITPOLICY_H_
