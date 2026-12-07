#include "graphics/host_gpu/renderer/commandScheduler.h"

#include "common/assert.h"
#include "common/debugCounters.h"
#include "common/logging/log.h"
#include "graphics/host_gpu/graphicContext.h"
#include "graphics/host_gpu/renderer/debug.h"
#include "graphics/host_gpu/renderer/submitPolicy.h"

#include <algorithm>
#include <cinttypes>
#include <fmt/format.h>
#include <iterator>
#include <optional>
#include <utility>

namespace Libs::Graphics {

static thread_local CommandScheduler* g_deferred_callback_scheduler = nullptr;

CommandScheduler::CommandPool::CommandPool(GraphicContext& graphics, MasterSemaphore& master)
    : m_graphics(graphics), m_master(master) {
	EXIT_IF(graphics.queue_family == static_cast<uint32_t>(-1));
	vk::CommandPoolCreateInfo create {};
	create.queueFamilyIndex = graphics.queue_family;
	create.flags            = vk::CommandPoolCreateFlagBits::eTransient |
	                          vk::CommandPoolCreateFlagBits::eResetCommandBuffer;
	const auto result       = graphics.device.createCommandPool(&create, nullptr, &m_pool);
	EXIT_NOT_IMPLEMENTED(result != vk::Result::eSuccess || m_pool == nullptr);
}

CommandScheduler::CommandPool::~CommandPool() {
	m_graphics.device.destroyCommandPool(m_pool, nullptr);
}

size_t CommandScheduler::CommandPool::Grow() {
	const auto first = m_ticks.size();
	m_ticks.resize(first + GrowStep);
	m_buffers.resize(first + GrowStep);

	vk::CommandBufferAllocateInfo allocate {};
	allocate.commandPool        = m_pool;
	allocate.level              = vk::CommandBufferLevel::ePrimary;
	allocate.commandBufferCount = static_cast<uint32_t>(GrowStep);
	EXIT_IF(m_graphics.device.allocateCommandBuffers(&allocate, m_buffers.data() + first) !=
	        vk::Result::eSuccess);
	return first;
}

vk::CommandBuffer CommandScheduler::CommandPool::Commit() {
	auto       gpu_tick = m_master.KnownGpuTick();
	const auto search   = [this, &gpu_tick](size_t begin, size_t end) -> std::optional<size_t> {
		for (size_t index = begin; index < end; ++index) {
			if (gpu_tick >= m_ticks[index]) {
				m_ticks[index] = m_master.CurrentTick();
				return index;
			}
		}
		return std::nullopt;
	};

	auto found = search(m_hint, m_ticks.size());
	if (!found) {
		m_master.Refresh();
		gpu_tick = m_master.KnownGpuTick();
		found    = search(m_hint, m_ticks.size());
	}
	if (!found) {
		found = search(0, m_hint);
	}
	if (!found) {
		found           = Grow();
		m_ticks[*found] = m_master.CurrentTick();
	}

	m_hint = (*found + 1) % m_ticks.size();
	return m_buffers[*found];
}

bool CommandScheduler::InDeferredOperation() noexcept {
	return g_deferred_callback_scheduler != nullptr;
}

CommandScheduler::CommandScheduler(RenderContext& context, GraphicContext& graphics)
    : m_master(graphics), m_context(context), m_graphics(graphics),
      m_command_pool(graphics, m_master), m_command(*this),
      m_priority_thread([this](std::stop_token stop) { PriorityOperationsThread(stop); }) {
	m_debug_trace = gpu_stall_trace_enabled();
	if (m_debug_trace) {
		m_master.SetStallReporter(this, &CommandScheduler::ReportStalledTicksThunk);
	}
}

CommandScheduler::~CommandScheduler() {
	m_master.SetStallReporter(nullptr, nullptr);
	Shutdown();
}

void CommandScheduler::Shutdown() {
	{
		std::unique_lock lock(m_operation_mutex);
		if (m_operation_state == OperationState::Closed) {
			return;
		}
		if (g_deferred_callback_scheduler == this) {
			EXIT_IF(m_operation_state == OperationState::Open);
			// A priority callback cannot join its own runner, while a normal callback can be
			// executing inside the shutdown owner's final PopPendingOperations. The owning
			// thread will finish shutdown after this callback returns.
			return;
		}
		if (m_operation_state == OperationState::Draining) {
			m_operation_available.wait(
			    lock, [this] { return m_operation_state == OperationState::Closed; });
			return;
		}
		m_operation_state = OperationState::Draining;
	}
	if (!m_command.IsInvalid()) {
		Submit();
	}
	m_master.Wait(CurrentTick() - 1);
	PopPendingOperations();
	DrainPriorityOperations();
	m_priority_thread.request_stop();
	m_operation_available.notify_all();
	if (m_priority_thread.joinable()) {
		m_priority_thread.join();
	}
	{
		std::lock_guard lock(m_operation_mutex);
		EXIT_IF(!m_pending_operations.empty() || !m_priority_operations.empty() ||
		        m_priority_active_tick != 0);
		m_operation_state = OperationState::Closed;
	}
	m_operation_available.notify_all();
}

void CommandScheduler::Begin(HW::Context& registers, HW::UserConfig& user_config,
                             HW::Shader& shaders) {
	{
		std::lock_guard lock(m_operation_mutex);
		EXIT_IF(m_operation_state != OperationState::Open);
	}
	m_command.Bind(registers, user_config, shaders);

	if (m_command.IsInvalid()) {
		BeginNext();
	}
}

void CommandScheduler::Flush() {
	SubmitInfo submit;
	Flush(submit);
}

void CommandScheduler::Flush(SubmitInfo& submit) {
	EXIT_IF(m_command.IsInvalid());
	if (CanSkipFlush(submit)) {
		Common::DebugCounters::AddFault(
		    Common::DebugCounters::FaultCounter::SchedulerFlushSkipped);
		// A skipped draw can cache dynamic state without recording into the open buffer.
		m_dynamic_state.Invalidate();
		return;
	}
	Submit(submit);
	BeginNext();
}

bool CommandScheduler::CanSkipFlush(const SubmitInfo& submit) {
	if (m_command.HasRecordedWork() || submit.num_wait_semaphores != 0 ||
	    submit.num_signal_semaphores != 0) {
		return false;
	}
	const auto      tick = CurrentTick();
	std::lock_guard lock(m_operation_mutex);
	const bool      pending_at =
	    !m_pending_operations.empty() && m_pending_operations.front().tick <= tick;
	const bool priority_at =
	    m_priority_active_tick != 0 ||
	    (!m_priority_operations.empty() && m_priority_operations.front().tick <= tick);
	return CanSkipEmptyFlush({
	    .pending_at_current_tick            = pending_at,
	    .priority_at_or_before_current_tick = priority_at,
	});
}

void CommandScheduler::Finish() {
	Common::DebugCounters::ScopedSubmitOrigin origin(
	    Common::DebugCounters::SubmitOrigin::Finish);
	CheckActive();
	if (!m_command.IsInvalid()) {
		Submit();
	}
	m_master.Wait(CurrentTick() - 1);
	BeginNext();
	PopPendingOperations();
}

void CommandScheduler::Wait(uint64_t tick, bool trace_download) {
	EXIT_IF(tick > CurrentTick());
	if (tick == CurrentTick()) {
		CheckActive();
		// A stream-buffer wrap can wait while a draw is being prepared through a reference to
		// Current(). The wrapper stays stable while its pooled Vulkan buffer is retired. Deferred
		// resources are released only at the next GPU operation boundary.
		if (trace_download && Common::DebugCounters::FaultTraceEnabled()) {
			using Common::DebugCounters::FaultCounter;
			uint64_t submitted_tick = 0;
			{
				Common::DebugCounters::ScopedSubmitOrigin origin(
				    Common::DebugCounters::SubmitOrigin::Download);
				Common::DebugCounters::ScopedFaultTimer timer(FaultCounter::DownloadSubmitNs);
				submitted_tick = Submit();
			}
			EXIT_IF(submitted_tick != tick);
			m_master.Refresh();
			if (const auto known = m_master.KnownGpuTick(); known >= tick) {
				Common::DebugCounters::AddFault(FaultCounter::DownloadAlreadyFree);
			} else {
				Common::DebugCounters::AddFault(FaultCounter::DownloadTickLag, tick - known);
			}
			{
				Common::DebugCounters::ScopedFaultTimer timer(
				    FaultCounter::DownloadSemaNs,
				    Common::DebugCounters::DownloadSemaOriginCounter(
				        Common::DebugCounters::CurrentReadOrigin()));
				m_master.Wait(tick);
			}
			{
				Common::DebugCounters::ScopedFaultTimer timer(FaultCounter::DownloadNextNs);
				BeginNext();
			}
			return;
		}
		const auto submitted_tick = Submit();
		EXIT_IF(submitted_tick != tick);
		m_master.Wait(tick);
		BeginNext();
	} else {
		m_master.Wait(tick);
	}
}

void CommandScheduler::PopPendingOperations() {
	for (;;) {
		PendingOperation operation;
		{
			std::lock_guard lock(m_operation_mutex);
			if (m_pending_operations.empty() || !IsFree(m_pending_operations.front().tick)) {
				return;
			}
			operation = std::move(m_pending_operations.front());
			m_pending_operations.pop();
		}
		WaitPriorityOperations(operation.tick);
		RunOperation(std::move(operation.callback));
	}
}

void CommandScheduler::DeferOperation(Common::UniqueFunction<void>&& operation) {
	QueueOperation(std::move(operation), false);
}

void CommandScheduler::DeferPriorityOperation(Common::UniqueFunction<void>&& operation) {
	QueueOperation(std::move(operation), true);
}

void CommandScheduler::QueueOperation(Common::UniqueFunction<void>&& operation, bool priority) {
	CheckActive();
	EXIT_IF(!operation);
	std::unique_lock lock(m_operation_mutex);
	if (m_operation_state == OperationState::Open) {
		auto& queue = priority ? m_priority_operations : m_pending_operations;
		queue.push({std::move(operation), CurrentTick()});
		lock.unlock();
		if (priority) {
			m_operation_available.notify_one();
		}
		return;
	}
	if (g_deferred_callback_scheduler != this) {
		m_operation_available.wait(lock,
		                           [this] { return m_operation_state == OperationState::Closed; });
	}
	lock.unlock();
	operation();
}

bool CommandScheduler::HasPendingPriorityOperations() {
	std::lock_guard lock(m_operation_mutex);
	return !m_priority_operations.empty() || m_priority_active_tick != 0;
}

void CommandScheduler::PriorityOperationsThread(std::stop_token stop) {
	while (!stop.stop_requested()) {
		PendingOperation operation;
		{
			std::unique_lock lock(m_operation_mutex);
			m_operation_available.wait(lock, [this, &stop] {
				return stop.stop_requested() || !m_priority_operations.empty();
			});
			if (stop.stop_requested()) {
				return;
			}
			operation = std::move(m_priority_operations.front());
			m_priority_operations.pop();
			m_priority_active_tick = operation.tick;
		}
		m_master.Wait(operation.tick);
		if (!stop.stop_requested()) {
			RunOperation(std::move(operation.callback));
		}
		{
			std::lock_guard lock(m_operation_mutex);
			m_priority_active_tick = 0;
		}
		m_operation_available.notify_all();
	}
}

void CommandScheduler::DrainPriorityOperations() {
	EXIT_IF(g_deferred_callback_scheduler == this);
	std::unique_lock lock(m_operation_mutex);
	m_operation_available.wait(
	    lock, [this] { return m_priority_operations.empty() && m_priority_active_tick == 0; });
}

void CommandScheduler::WaitPriorityOperations(uint64_t tick) {
	EXIT_IF(g_deferred_callback_scheduler == this);
	std::unique_lock lock(m_operation_mutex);
	m_operation_available.wait(lock, [this, tick] {
		const bool active_before_or_at =
		    m_priority_active_tick != 0 && m_priority_active_tick <= tick;
		const bool queued_before_or_at =
		    !m_priority_operations.empty() && m_priority_operations.front().tick <= tick;
		return !active_before_or_at && !queued_before_or_at;
	});
}

void CommandScheduler::RunOperation(Common::UniqueFunction<void>&& operation) {
	auto* previous                = g_deferred_callback_scheduler;
	g_deferred_callback_scheduler = this;
	operation();
	g_deferred_callback_scheduler = previous;
}

bool CommandScheduler::IsFree(uint64_t tick) {
	if (m_master.IsFree(tick)) {
		return true;
	}
	m_master.Refresh();
	return m_master.IsFree(tick);
}

void CommandScheduler::CheckActive() const {
	EXIT_IF(!Active());
}

CommandBuffer& CommandScheduler::Current() {
	EXIT_IF(m_command.IsInvalid());
	return m_command;
}

CommandBuffer& CommandScheduler::BeginCommand() {
	EXIT_IF(!m_command.IsInvalid());
	m_command.m_buffer = m_command_pool.Commit();
	m_command.Begin();
	m_dynamic_state.Invalidate();
	if (m_debug_trace) {
		std::lock_guard lock(m_debug_mutex);
		m_debug_window.Reset();
	}
	return m_command;
}

void CommandScheduler::RecordDebugOp(std::string op) {
	if (!m_debug_trace) {
		return;
	}
	std::lock_guard lock(m_debug_mutex);
	m_debug_window.Add(std::move(op));
}

uint64_t CommandScheduler::Submit(SubmitInfo submit) {
	EXIT_IF(m_command.IsInvalid());

	const bool had_work = m_command.HasRecordedWork();
	m_command.End();
	const auto buffer   = m_command.m_buffer;
	auto&      graphics = m_graphics;
	EXIT_IF(graphics.queue == nullptr);

	vk::Result result;
	uint64_t   tick;
	{
		Common::LockGuard lock(graphics.queue_mutex);
		tick = m_master.NextTick();
		submit.AddSignal(m_master.Handle(), tick);

		vk::TimelineSemaphoreSubmitInfo timeline_info {};
		timeline_info.waitSemaphoreValueCount   = submit.num_wait_semaphores;
		timeline_info.pWaitSemaphoreValues      = submit.wait_ticks.data();
		timeline_info.signalSemaphoreValueCount = submit.num_signal_semaphores;
		timeline_info.pSignalSemaphoreValues    = submit.signal_ticks.data();

		vk::SubmitInfo submit_info {};
		submit_info.pNext                = &timeline_info;
		submit_info.waitSemaphoreCount   = submit.num_wait_semaphores;
		submit_info.pWaitSemaphores      = submit.wait_semaphores.data();
		submit_info.pWaitDstStageMask    = submit.wait_stages.data();
		submit_info.commandBufferCount   = 1;
		submit_info.pCommandBuffers      = &buffer;
		submit_info.signalSemaphoreCount = submit.num_signal_semaphores;
		submit_info.pSignalSemaphores    = submit.signal_semaphores.data();

		result = graphics.queue.submit(1, &submit_info, nullptr);
	}
	Common::DebugCounters::Add(Common::DebugCounters::Counter::QueueSubmits);
	Common::DebugCounters::AddFault(Common::DebugCounters::FaultCounter::SchedulerSubmits);
	Common::DebugCounters::AddOriginSubmit();
	if (!had_work) {
		Common::DebugCounters::AddFault(
		    Common::DebugCounters::FaultCounter::SchedulerEmptySubmits);
	}

	if (result != vk::Result::eSuccess) {
		EXIT("vkQueueSubmit failed: %s, tick=%" PRIu64 "\n", vk::to_string(result).c_str(), tick);
	}

	if (m_debug_trace) {
		const bool     verbose = graphics_debug_dump_enabled();
		DebugTickTrace trace {};
		std::string    first_op;
		std::lock_guard lock(m_debug_mutex);
		auto window      = m_debug_window.Take();
		trace.tick       = tick;
		trace.total_ops  = window.total;
		trace.tail_first = window.tail_first;
		trace.ops        = std::move(window.head);
		trace.tail       = std::move(window.tail);
		trace.last_op    = std::move(window.last);
		if (verbose && !trace.ops.empty()) {
			first_op = trace.ops.front();
		}
		if (trace.total_ops != 0) {
			const auto  total = trace.total_ops;
			std::string last;
			if (verbose) {
				last = trace.last_op;
			}
			m_debug_ticks.push_back(std::move(trace));
			while (m_debug_ticks.size() > DebugMaxTicks) {
				m_debug_ticks.pop_front();
			}
			if (verbose) {
				LOGF("CommandScheduler::Submit: tick=%" PRIu64 " known=%" PRIu64 " ops=%u "
				     "first=[%s] last=[%s]\n",
				     tick, m_master.KnownGpuTick(), total, first_op.c_str(), last.c_str());
			}
		} else if (verbose) {
			LOGF("CommandScheduler::Submit: tick=%" PRIu64 " known=%" PRIu64 " ops=0\n", tick,
			     m_master.KnownGpuTick());
		}
	}

	m_command.m_buffer = nullptr;
	return tick;
}

void CommandScheduler::ReportStalledTicksThunk(void* user, uint64_t waiting_tick,
                                               uint64_t known_tick) {
	static_cast<CommandScheduler*>(user)->ReportStalledTicks(waiting_tick, known_tick);
}

void CommandScheduler::ReportStalledTicks(uint64_t waiting_tick, uint64_t known_tick) {
	fmt::memory_buffer out;
	{
		std::lock_guard lock(m_debug_mutex);
		fmt::format_to(std::back_inserter(out),
		               "CommandScheduler({}) uncompleted ticks in ({}, {}]:\n",
		               static_cast<const void*>(this), known_tick, waiting_tick);
		bool found = false;
		for (const auto& trace: m_debug_ticks) {
			if (trace.tick <= known_tick || trace.tick > waiting_tick) {
				continue;
			}
			found = true;
			fmt::format_to(std::back_inserter(out), "  tick={} ops={} last=[{}]\n", trace.tick,
			               trace.total_ops, trace.last_op);
			for (size_t i = 0; i < trace.ops.size(); ++i) {
				fmt::format_to(std::back_inserter(out), "    [{}] {}\n", i, trace.ops[i]);
			}
			if (!trace.tail.empty()) {
				if (trace.tail_first > trace.ops.size()) {
					fmt::format_to(std::back_inserter(out),
					               "    ... {} middle ops omitted (tail below)\n",
					               trace.tail_first - trace.ops.size());
				}
				for (size_t j = 0; j < trace.tail.size(); ++j) {
					fmt::format_to(std::back_inserter(out), "    [{}] {}\n",
					               trace.tail_first + j, trace.tail[j]);
				}
			}
		}
		if (!found) {
			fmt::format_to(std::back_inserter(out),
			               "  (no recorded draw/dispatch ops retained for this scheduler)\n");
		}
	}
	out.push_back('\0');
	Log::WriteToConsoleAndLog(out.data());
}

void CommandScheduler::BeginNext() {
	CheckActive();
	BeginCommand();
}

} // namespace Libs::Graphics
