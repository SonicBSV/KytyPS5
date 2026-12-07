#include "graphics/host_gpu/renderer/masterSemaphore.h"

#include "common/assert.h"
#include "common/debugCounters.h"
#include "common/logging/log.h"
#include "graphics/host_gpu/graphicContext.h"
#include "graphics/host_gpu/renderer/debug.h"

#include <chrono>
#include <fmt/format.h>

namespace Libs::Graphics {

MasterSemaphore::MasterSemaphore(GraphicContext& graphics): m_graphics(graphics) {
	vk::SemaphoreTypeCreateInfo type_info {};
	type_info.semaphoreType = vk::SemaphoreType::eTimeline;
	type_info.initialValue  = 0;

	vk::SemaphoreCreateInfo create_info {};
	create_info.pNext = &type_info;

	const auto result = m_graphics.device.createSemaphore(&create_info, nullptr, &m_semaphore);
	EXIT_NOT_IMPLEMENTED(result != vk::Result::eSuccess || m_semaphore == nullptr);
}

MasterSemaphore::~MasterSemaphore() {
	m_graphics.device.destroySemaphore(m_semaphore, nullptr);
}

void MasterSemaphore::Refresh() {
	uint64_t   counter = 0;
	const auto result  = m_graphics.device.getSemaphoreCounterValue(m_semaphore, &counter);
	if (result != vk::Result::eSuccess) {
		Log::WriteToConsoleAndLog(
		    fmt::format("MasterSemaphore: vkGetSemaphoreCounterValue failed: {} ({})\n",
		                vk::to_string(result), static_cast<int>(result)));
	}
	EXIT_NOT_IMPLEMENTED(result != vk::Result::eSuccess);

	auto known = m_gpu_tick.load(std::memory_order_acquire);
	while (known < counter &&
	       !m_gpu_tick.compare_exchange_weak(known, counter, std::memory_order_release,
	                                         std::memory_order_relaxed)) {
	}
}

void MasterSemaphore::Wait(uint64_t tick) {
	if (IsFree(tick)) {
		return;
	}
	Refresh();
	if (IsFree(tick)) {
		return;
	}

	// Refresh() only reads the counter and takes no locks. A short adaptive spin catches slices
	// that complete just after Submit() without paying a blocking semaphore wake-up; genuinely
	// long GPU waits collapse the budget toward zero (with a rare re-arming probe).
	if (const uint32_t spin_ns = SpinBudgetForCall(m_spin); spin_ns != 0) {
		using Common::DebugCounters::FaultCounter;
		const bool trace    = Common::DebugCounters::FaultTraceEnabled();
		const auto begin    = std::chrono::steady_clock::now();
		const auto deadline = begin + std::chrono::nanoseconds(spin_ns);
		bool       hit      = false;
		for (;;) {
			Refresh();
			if (IsFree(tick)) {
				hit = true;
				break;
			}
			if (std::chrono::steady_clock::now() >= deadline) {
				break;
			}
			SpinCpuRelax();
		}
		RecordSpinOutcome(m_spin, spin_ns, hit);
		if (trace) {
			Common::DebugCounters::AddFault(hit ? FaultCounter::SemaSpinHits
			                                    : FaultCounter::SemaSpinMisses);
			Common::DebugCounters::AddFault(FaultCounter::SemaSpinBudgetSumNs, spin_ns);
			if (hit) {
				const auto elapsed = static_cast<uint64_t>(
				    std::chrono::duration_cast<std::chrono::nanoseconds>(
				        std::chrono::steady_clock::now() - begin)
				        .count());
				Common::DebugCounters::AddFault(FaultCounter::SemaSpinHitNs, elapsed);
			}
		}
		if (hit) {
			return;
		}
	}

	vk::SemaphoreWaitInfo wait_info {};
	wait_info.semaphoreCount = 1;
	wait_info.pSemaphores    = &m_semaphore;
	wait_info.pValues        = &tick;

	Common::DebugCounters::ScopedTimer timer(Common::DebugCounters::Counter::GpuWaits,
	                                         Common::DebugCounters::Counter::GpuWaitNs);
	vk::Result result;
	if (!gpu_stall_trace_enabled()) {
		result = m_graphics.device.waitSemaphores(&wait_info, UINT64_MAX);
	} else {
		// Bounded slices surface a stuck tick without changing normal-run waits. Refresh also
		// notices device loss instead of waiting forever on a dead queue.
		constexpr uint64_t slice_ns = 2'000'000'000ull;
		const auto         begin    = std::chrono::steady_clock::now();
		uint32_t           timeouts = 0;
		for (;;) {
			result = m_graphics.device.waitSemaphores(&wait_info, slice_ns);
			if (result != vk::Result::eTimeout) {
				break;
			}
			Refresh();
			if (IsFree(tick)) {
				result = vk::Result::eSuccess;
				break;
			}
			timeouts++;
			if (timeouts == 2 || (timeouts % 5u == 0 && timeouts <= 30u)) {
				const auto waited_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
				                           std::chrono::steady_clock::now() - begin)
				                           .count();
				const auto known = KnownGpuTick();
				Log::WriteToConsoleAndLog(
				    fmt::format("MasterSemaphore::Wait stalled: tick={} known={} waited_ms={}\n",
				                tick, known, waited_ms));
				if (const auto reporter = m_stall_reporter.load(std::memory_order_acquire)) {
					reporter(m_stall_user.load(std::memory_order_relaxed), tick, known);
				}
			}
		}
	}
	if (result != vk::Result::eSuccess) {
		Log::WriteToConsoleAndLog(
		    fmt::format("MasterSemaphore: vkWaitSemaphores failed (tick {}): {} ({})\n", tick,
		                vk::to_string(result), static_cast<int>(result)));
	}
	EXIT_NOT_IMPLEMENTED(result != vk::Result::eSuccess);
	Refresh();
}

} // namespace Libs::Graphics
