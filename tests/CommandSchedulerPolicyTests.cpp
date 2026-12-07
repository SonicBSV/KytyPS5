#include "graphics/host_gpu/renderer/debugOpWindow.h"
#include "graphics/host_gpu/renderer/spinWaitPolicy.h"
#include "graphics/host_gpu/renderer/submitPolicy.h"

#include <cstdio>
#include <string>

using Libs::Graphics::CanSkipEmptyFlush;
using Libs::Graphics::DebugOpWindow;
using Libs::Graphics::EmptyFlushState;
using Libs::Graphics::kSpinInitialNs;
using Libs::Graphics::kSpinMaxNs;
using Libs::Graphics::kSpinProbeEvery;
using Libs::Graphics::kSpinProbeNs;
using Libs::Graphics::BeginSpinWait;
using Libs::Graphics::FinishSpinWait;
using Libs::Graphics::SpinWaitState;

static bool CheckSpinPolicy(unsigned& tested) {
  SpinWaitState growing {};
  if (BeginSpinWait(growing) != kSpinInitialNs || kSpinInitialNs == 0 ||
      kSpinInitialNs > kSpinMaxNs) {
    std::fprintf(stderr, "spin: bad initial budget\n");
    return false;
  }
  for (unsigned i = 0; i < 64u; ++i) {
    const auto budget = BeginSpinWait(growing);
    FinishSpinWait(growing, budget, true);
    if (BeginSpinWait(growing) > kSpinMaxNs) {
      std::fprintf(stderr, "spin: budget exceeded cap\n");
      return false;
    }
    ++tested;
  }
  if (BeginSpinWait(growing) != kSpinMaxNs) {
    std::fprintf(stderr, "spin: hits did not saturate at cap\n");
    return false;
  }
  ++tested;

  // Consecutive misses halve the budget down to zero, then only 1 in kSpinProbeEvery calls
  // pays a small probe; a probe hit immediately re-arms useful spinning.
  SpinWaitState shrinking {};
  unsigned collapse_steps = 0;
  while (shrinking.budget_ns != 0 && collapse_steps < 32u) {
    const auto budget = BeginSpinWait(shrinking);
    FinishSpinWait(shrinking, budget, false);
    if (shrinking.budget_ns >= budget) {
      std::fprintf(stderr, "spin: miss did not shrink %u -> %u\n", budget,
                   shrinking.budget_ns);
      return false;
    }
    ++collapse_steps;
    ++tested;
  }
  if (shrinking.budget_ns != 0) {
    std::fprintf(stderr, "spin: misses did not collapse in 32 steps\n");
    return false;
  }
  ++tested;
  const auto aligned_probe_counter =
      (kSpinProbeEvery - shrinking.probe_counter % kSpinProbeEvery) % kSpinProbeEvery;
  for (unsigned i = 0; i < aligned_probe_counter; ++i) {
    if (const auto b = BeginSpinWait(shrinking); b != 0) {
      FinishSpinWait(shrinking, b, false);
    }
  }
  shrinking.probe_counter = 0;
  unsigned probes = 0;
  unsigned total_probe_cost = 0;
  for (unsigned i = 0; i < 64u; ++i) {
    const auto budget = BeginSpinWait(shrinking);
    if (budget != 0) {
      ++probes;
      total_probe_cost += budget;
      if (budget != kSpinProbeNs) {
        std::fprintf(stderr, "spin: collapsed state used non-probe budget %u\n", budget);
        return false;
      }
    }
    if (budget != 0) {
      FinishSpinWait(shrinking, budget, false);
    }
    ++tested;
  }
  if (shrinking.budget_ns != 0 || probes != 64u / kSpinProbeEvery ||
      total_probe_cost != probes * kSpinProbeNs) {
    std::fprintf(stderr, "spin: steady collapsed probes=%u cost=%u\n", probes,
                 total_probe_cost);
    return false;
  }
  ++tested;

  // Mirror MasterSemaphore::Wait exactly: zero-budget calls skip FinishSpinWait entirely.
  // A collapsed state must still reach a fresh probe within kSpinProbeEvery calls.
  {
    SpinWaitState live {};
    for (unsigned i = 0; i < 32u && live.budget_ns != 0; ++i) {
      const auto budget = BeginSpinWait(live);
      if (budget != 0) {
        FinishSpinWait(live, budget, false);
      }
    }
    unsigned live_probes = 0;
    for (unsigned i = 0; i < kSpinProbeEvery * 2u; ++i) {
      const auto budget = BeginSpinWait(live);
      if (budget != 0) {
        ++live_probes;
        FinishSpinWait(live, budget, false);
      }
    }
    if (live_probes == 0) {
      std::fprintf(stderr, "spin: probe counter stuck after collapse (counter=%u)\n",
                   live.probe_counter);
      return false;
    }
    ++tested;
  }

  SpinWaitState collapsed {};
  collapsed.budget_ns = 0;
  collapsed.probe_counter = kSpinProbeEvery - 1u;
  if (BeginSpinWait(collapsed) != 0) {
    std::fprintf(stderr, "spin: non-probe call spun in collapsed state\n");
    return false;
  }
  FinishSpinWait(collapsed, 0u, false);
  const auto probe = BeginSpinWait(collapsed);
  if (probe != kSpinProbeNs) {
    std::fprintf(stderr, "spin: expected probe, got %u\n", probe);
    return false;
  }
  FinishSpinWait(collapsed, probe, true);
  if (BeginSpinWait(collapsed) <= kSpinProbeNs || BeginSpinWait(collapsed) > kSpinMaxNs) {
    std::fprintf(stderr, "spin: probe hit did not re-arm\n");
    return false;
  }
  tested += 3;
  (void)total_probe_cost;
  return true;
}

static bool CheckDebugOpWindow(unsigned& tested) {
  // A stalled tick used to keep only its first 24 ops; a hang near submission end (e.g. hair
  // resolve before the final fullscreen draw) was lost in the omitted middle.
  for (const uint32_t total : {0u, 1u, 12u, 13u, 24u, 25u, 103u, 500u}) {
    DebugOpWindow window;
    for (uint32_t i = 0; i < total; ++i) {
      window.Add(std::to_string(i));
    }
    const auto snap = window.Take();
    if (snap.total != total || snap.head.size() + snap.tail.size() > 24u ||
        snap.head.size() > 12u || snap.tail.size() > 12u) {
      std::fprintf(stderr, "debug window: bad size for total=%u\n", total);
      return false;
    }
    if (total == 0) {
      if (!snap.last.empty() || !snap.head.empty() || !snap.tail.empty()) {
        std::fprintf(stderr, "debug window: empty tick retained ops\n");
        return false;
      }
    } else if (snap.last != std::to_string(total - 1u)) {
      std::fprintf(stderr, "debug window: wrong last op for total=%u\n", total);
      return false;
    }
    for (size_t i = 0; i < snap.head.size(); ++i) {
      if (snap.head[i] != std::to_string(i)) {
        std::fprintf(stderr, "debug window: bad head[%zu] for total=%u\n", i, total);
        return false;
      }
    }
    const uint32_t expected_tail_first = total > 24u ? total - 12u : (total > 12u ? 12u : total);
    const size_t expected_tail = total > 24u ? 12u : (total > 12u ? total - 12u : 0u);
    if (snap.tail_first != expected_tail_first || snap.tail.size() != expected_tail ||
        snap.tail_first < snap.head.size()) {
      std::fprintf(stderr, "debug window: bad tail bounds for total=%u (first=%u size=%zu)\n",
                   total, snap.tail_first, snap.tail.size());
      return false;
    }
    for (size_t j = 0; j < snap.tail.size(); ++j) {
      if (snap.tail[j] != std::to_string(snap.tail_first + j)) {
        std::fprintf(stderr, "debug window: bad tail[%zu] for total=%u\n", j, total);
        return false;
      }
    }
    // Take() leaves the window reusable for the next tick.
    window.Add("next");
    const auto next = window.Take();
    if (next.total != 1u || next.head.size() != 1u || next.head[0] != "next" ||
        !next.tail.empty()) {
      std::fprintf(stderr, "debug window: state leaked across ticks\n");
      return false;
    }
    ++tested;
  }
  return true;
}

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

  if (!CheckSpinPolicy(tested) || !CheckDebugOpWindow(tested)) {
    return 1;
  }

  std::printf("CommandSchedulerPolicyTests: %u cases passed\n", tested);
  return 0;
}
