#include "graphics/host_gpu/renderer/submitPolicy.h"

#include <cstdio>

using Libs::Graphics::CanSkipEmptyFlush;
using Libs::Graphics::EmptyFlushState;

int main() {
  // Only a buffer with no recorded commands, no external semaphores and no callback waiting on
  // CurrentTick() may keep its open command buffer instead of submitting an empty tick.
  unsigned tested = 0;
  for (unsigned mask = 0; mask < 32u; ++mask) {
    const EmptyFlushState state {
        .recorded_work                      = (mask & 1u) != 0,
        .wait_semaphores                    = (mask & 2u) != 0 ? 1u : 0u,
        .signal_semaphores                  = (mask & 4u) != 0 ? 1u : 0u,
        .pending_at_current_tick            = (mask & 8u) != 0,
        .priority_at_or_before_current_tick = (mask & 16u) != 0,
    };
    const bool skip = CanSkipEmptyFlush(state);
    if (skip != (mask == 0u)) {
      std::fprintf(stderr, "CommandSchedulerPolicyTests: mask=%u skip=%d\n", mask, skip);
      return 1;
    }
    ++tested;
  }

  static_assert(CanSkipEmptyFlush(EmptyFlushState {}));
  static_assert(!CanSkipEmptyFlush(EmptyFlushState {.recorded_work = true}));
  static_assert(!CanSkipEmptyFlush(EmptyFlushState {.wait_semaphores = 1}));
  static_assert(!CanSkipEmptyFlush(EmptyFlushState {.signal_semaphores = 1}));
  static_assert(!CanSkipEmptyFlush(EmptyFlushState {.pending_at_current_tick = true}));
  static_assert(
      !CanSkipEmptyFlush(EmptyFlushState {.priority_at_or_before_current_tick = true}));

  for (uint32_t count = 1; count <= 3u; ++count) {
    if (CanSkipEmptyFlush(EmptyFlushState {.wait_semaphores = count}) ||
        CanSkipEmptyFlush(EmptyFlushState {.signal_semaphores = count})) {
      std::fprintf(stderr, "CommandSchedulerPolicyTests: semaphore count %u skipped\n", count);
      return 1;
    }
    tested += 2;
  }

  std::printf("CommandSchedulerPolicyTests: %u cases passed\n", tested);
  return 0;
}
