#ifndef EMULATOR_SRC_GRAPHICS_HOST_GPU_RENDERER_SUBMITPOLICY_H_
#define EMULATOR_SRC_GRAPHICS_HOST_GPU_RENDERER_SUBMITPOLICY_H_

#include <cstdint>

namespace Libs::Graphics {

struct EmptyFlushState {
	bool     recorded_work                      = false;
	uint32_t wait_semaphores                    = 0;
	uint32_t signal_semaphores                  = 0;
	bool     pending_at_current_tick            = false;
	bool     priority_at_or_before_current_tick = false;
};

// An unrecorded buffer orders no work. Submitting it only adds an empty queue tick unless a
// semaphore or a deferred callback needs CurrentTick() to be published: in particular the
// priority thread may already hold CurrentTick() in m_priority_active_tick and wait on it.
[[nodiscard]] constexpr bool CanSkipEmptyFlush(const EmptyFlushState& state) noexcept {
	return !state.recorded_work && state.wait_semaphores == 0 && state.signal_semaphores == 0 &&
	       !state.pending_at_current_tick && !state.priority_at_or_before_current_tick;
}

} // namespace Libs::Graphics

#endif // EMULATOR_SRC_GRAPHICS_HOST_GPU_RENDERER_SUBMITPOLICY_H_
