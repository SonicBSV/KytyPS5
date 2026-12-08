#include "common/threads.h"
#include "graphics/host_gpu/renderer/debugOpWindow.h"
#include "graphics/host_gpu/renderer/renderUnlockScope.h"
#include "graphics/host_gpu/renderer/spinWaitPolicy.h"
#include "graphics/host_gpu/renderer/submitPolicy.h"

#include <atomic>
#include <chrono>
#include <cstdio>
#include <string>
#include <string_view>
#include <thread>

using Libs::Graphics::CanSkipEmptyFlush;
using Libs::Graphics::DebugOpWindow;
using Libs::Graphics::kDebugHeadOps;
using Libs::Graphics::kDebugOpTextBytes;
using Libs::Graphics::kDebugRetainedOps;
using Libs::Graphics::kDebugTailOps;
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
  // The 23G tick had 126 ops; retain every op without allocating in RecordDebugOp.
  for (const uint32_t total : {0u, 1u, 24u, 25u, 64u, 65u, 103u, 126u, 128u, 129u,
                               138u, 500u}) {
    DebugOpWindow window;
    for (uint32_t i = 0; i < total; ++i) {
      const auto op = std::to_string(i);
      window.Add(op);
    }
    const auto snap = window.Take();
    const auto expected_head = total < kDebugHeadOps ? total : kDebugHeadOps;
    const auto remaining = total - expected_head;
    const auto expected_tail = remaining < kDebugTailOps ? remaining : kDebugTailOps;
    const auto expected_tail_first = total - expected_tail;
    const auto tail_inserted = total > kDebugHeadOps ? total - kDebugHeadOps : 0u;
    const auto expected_tail_start =
        expected_tail == kDebugTailOps ? tail_inserted % kDebugTailOps : 0u;
    if (snap.total != total || snap.head_count != expected_head ||
        snap.tail_count != expected_tail || snap.tail_first != expected_tail_first ||
        snap.tail_start != expected_tail_start ||
        snap.head_count + snap.tail_count > kDebugRetainedOps) {
      std::fprintf(stderr, "debug window: bad bounds for total=%u\n", total);
      return false;
    }
    if (total > 16u &&
        (snap.head_count <= 16u || snap.head[16].View() != std::string_view("16"))) {
      std::fprintf(stderr, "debug window: op 16 missing for total=%u\n", total);
      return false;
    }
    if (total <= kDebugRetainedOps && snap.tail_first != snap.head_count) {
      std::fprintf(stderr, "debug window: contiguous tick has a gap for total=%u\n", total);
      return false;
    }
    if (total == 0u) {
      if (!snap.last.View().empty() || snap.head_count != 0u || snap.tail_count != 0u) {
        std::fprintf(stderr, "debug window: empty tick retained ops\n");
        return false;
      }
    } else {
      const auto expected = std::to_string(total - 1u);
      if (snap.last.View() != std::string_view(expected)) {
        std::fprintf(stderr, "debug window: wrong last op for total=%u\n", total);
        return false;
      }
    }
    for (size_t i = 0; i < snap.head_count; ++i) {
      const auto expected = std::to_string(i);
      if (snap.head[i].View() != std::string_view(expected)) {
        std::fprintf(stderr, "debug window: bad head[%zu] for total=%u\n", i, total);
        return false;
      }
    }
    for (size_t j = 0; j < snap.tail_count; ++j) {
      const auto expected = std::to_string(snap.tail_first + j);
      if (snap.TailAt(j).View() != std::string_view(expected)) {
        std::fprintf(stderr, "debug window: bad tail[%zu] for total=%u\n", j, total);
        return false;
      }
    }
    window.Add("next");
    const auto next = window.Take();
    if (next.total != 1u || next.head_count != 1u || next.tail_count != 0u ||
        next.head[0].View() != std::string_view("next")) {
      std::fprintf(stderr, "debug window: state leaked across ticks\n");
      return false;
    }
    ++tested;
  }

  DebugOpWindow window;
  const std::string long_op(kDebugOpTextBytes + 8u, 'x');
  window.Add(long_op);
  const auto truncated_snapshot = window.Take();
  const auto truncated = truncated_snapshot.last.View();
  if (truncated.size() != kDebugOpTextBytes - 1u ||
      truncated.substr(truncated.size() - 3u) != std::string_view("...")) {
    std::fprintf(stderr, "debug window: long op was not bounded and marked\n");
    return false;
  }
  ++tested;
  return true;
}

static bool CheckRenderUnlockScope(unsigned& tested) {
  using Libs::Graphics::RendererUnlockSlot;
  using Libs::Graphics::ScopedRendererUnlock;
  Common::Mutex render_mutex;
  Common::Mutex unrelated;
  RendererUnlockSlot slot;
  if (slot.Get() != nullptr) {
    std::fprintf(stderr, "render unlock: default slot is not empty\n");
    return false;
  }
  {
    // Null slot (direct PipelineCache calls in tests / prewarm) never touches a mutex.
    ScopedRendererUnlock noop(slot);
    ++tested;
  }

  std::atomic<bool> release_entered{false};
  std::atomic<bool> peer_acquired{false};
  std::atomic<bool> peer_saw_inside{false};
  std::atomic<bool> stop_peer{false};
  std::thread peer([&] {
    while (!release_entered.load(std::memory_order_acquire)) {
      std::this_thread::yield();
    }
    render_mutex.Lock();
    peer_saw_inside.store(true, std::memory_order_relaxed);
    peer_acquired.store(true, std::memory_order_release);
    while (!stop_peer.load(std::memory_order_acquire)) {
      std::this_thread::yield();
    }
    render_mutex.Unlock();
  });

  bool ok = true;
  {
    Common::LockGuard held(render_mutex);
    {
      RendererUnlockSlot::Scope outer(slot, render_mutex);
      if (slot.Get() != &render_mutex) ok = false;
      {
        RendererUnlockSlot::Scope nested(slot, unrelated);
        if (slot.Get() != &unrelated) ok = false;
        ++tested;
      }
      if (slot.Get() != &render_mutex) ok = false;
      {
        ScopedRendererUnlock release(slot);
        release_entered.store(true, std::memory_order_release);
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
        while (!peer_acquired.load(std::memory_order_acquire) &&
               std::chrono::steady_clock::now() < deadline) {
          std::this_thread::yield();
        }
        if (!peer_acquired.load(std::memory_order_acquire) ||
            !peer_saw_inside.load(std::memory_order_relaxed)) {
          ok = false;
        }
        stop_peer.store(true, std::memory_order_release);
        ++tested;
      }
    }
    if (slot.Get() != nullptr) ok = false;
    ++tested;
  }
  {
    // Balanced unlock/relock leaves the mutex usable after LockGuard releases it.
    Common::LockGuard reacquired(render_mutex);
    ++tested;
  }
  peer.join();
  if (!ok) {
    std::fprintf(stderr, "render unlock: peer did not enter during release or slot leaked\n");
    return false;
  }
  tested += 2u;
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

  if (!CheckSpinPolicy(tested) || !CheckDebugOpWindow(tested) ||
      !CheckRenderUnlockScope(tested)) {
    return 1;
  }

  std::printf("CommandSchedulerPolicyTests: %u cases passed\n", tested);
  return 0;
}
