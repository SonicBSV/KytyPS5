#ifndef KYTY_COMMON_DEBUG_COUNTERS_H_
#define KYTY_COMMON_DEBUG_COUNTERS_H_

#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>

namespace Common::DebugCounters {

static_assert(std::atomic<uint64_t>::is_always_lock_free && std::atomic<bool>::is_always_lock_free);

// Collect events only while the panel is visible. Relaxed, lock-free atomics keep updates
// cheap and safe in signal handlers. Rates come from comparing two snapshots.
enum class Counter {
	// GPU work.
	Draws,
	DrawInstances,
	IndirectDraws,
	Dispatches,
	QueueSubmits,
	GpuWaits, // CPU blocked on a GPU timeline semaphore.
	GpuWaitNs,
	GpuFaults, // Guest writes to GPU-tracked memory.
	ShadersCompiled,
	ShaderCompileNs,
	PipelinesCreated,
	PipelineCreateNs,
	// Caches.
	TextureUploadBytes,
	TextureDownloadBytes,
	TextureEvictions,
	ColorMetadataReadbacks, // CPU blocked reading back GPU-written DCC/CMASK metadata.
	ColorMetadataReadbackNs,
	ColorMetadataChecks, // GPU clear-key checks of DCC/CMASK metadata.
	BufferUploadBytes,
	BufferDownloadBytes,
	BufferEvictions,
	// Presentation.
	FlipsRequested,
	FlipsRejected, // Guest flip queue was full.
	LateVblanks,   // The present thread fell behind the vblank rate.
	SwapchainRecreations,
	DroppedPresents,
	// Emulator.
	EmulatedInstructions, // Host CPU lacked an instruction the guest used.
	UnresolvedImportCalls,
	GuestFileReadBytes,
	GuestFileWriteBytes,
	AudioUnderruns,
	// Overlapping host elapsed timings, including waits.
	GpuThreadBusyNs,
	PresentNs, // Includes image acquire and overlay preparation.
	PresentAcquireNs,
	OverlayNs,
	Count
};

enum class Peak { ShaderCompileNs, PipelineCreateNs, Count };

// Write/read-watch fault breakdown for --gpu-stall-trace. Same lock-free relaxed model as
// Counter, enabled independently so the 5 s summary works without the perf overlay.
enum class FaultCounter {
	ReadFaults,
	WriteFaults,
	WriteBackHits,
	WriteBackWaitNs,
	BufferFastWrites, // CPU-clean write unprotected on the faulting thread, no CP round-trip
	BufferSyncCalls,
	BufferSyncCallerNs,
	BufferUnregisteredWrites,
	BufferCpClean, // CP callback found no GPU-dirty bytes to download
	BufferFindNs,
	DownloadCalls,
	DownloadEmpty,
	DownloadBytes,
	DownloadBlocked, // GPU had not completed the readback tick before Wait
	DownloadWaitNs,
	DownloadPublishNs,
	TexInvalidateNs,
	HeapInvalidateNs,
	PageProtectCalls,
	PageProtectNs,
	BufferGpuThreadCalls,
	UploadRewatchRanges, // Read-only GPU upload clears CPU-dirty and re-arms write watch
	UploadRewatchBytes,
	OriginFault,
	OriginSpec,
	OriginVertex,
	OriginIndirect,
	OriginImageHeap,
	OriginTexView,
	OriginUnmap,
	OriginHostInvalidate,
	OriginTexExpand,
	OriginIndirectDispatch,
	OriginIndirectDrawCount,
	OriginNumInstances,
	OriginSrtWalker,
	OriginOther,
	DownloadWriteFlush,
	WriteHoldEntered,
	WriteHoldKept,
	WriteHoldExpired,
	DownloadSubmitNs,    // Queue lock + vkQueueSubmit inside a synchronous download
	DownloadSemaNs,      // MasterSemaphore::Wait after that submit
	DownloadNextNs,      // BeginNext + WaitPriorityOperations after that wait
	DownloadAlreadyFree, // Timeline already reached tick right after the submit
	DownloadTickLag,     // Sum of tick - KnownGpuTick for downloads still behind
	SchedulerSubmits,    // All CommandScheduler::Submit calls while fault tracing
	DownloadSemaFaultNs, // DownloadSemaNs split by read origin: Fault
	DownloadSemaDispatchNs,
	DownloadSemaWalkerNs,
	DownloadSemaOtherNs,
	SchedulerFlushSkipped, // Empty Flush() kept its open command buffer
	SchedulerEmptySubmits, // Submit() still sent a buffer with no recorded commands
	SubmitDownload,
	SubmitGuestSlice,
	SubmitFlip,
	SubmitWriteBack,
	SubmitFinish,
	SubmitSwapchain,
	SubmitOther,
	MaterializeNs,
	FindBuffersNs,
	RebindBuffersNs,
	RebindImagesNs,
	CommitBindingsNs,
	StreamPolls,
	StreamWaits,
	StreamWaitNs,
	RebindObtainNs,
	RebindTexInvNs,
	RebindTexInvCalls,
	RebindUploadNs,
	SemaSpinHits,
	SemaSpinMisses,
	SemaSpinBudgetSumNs,
	SemaSpinHitNs,
	ObtainCalls,         // BufferCache::ObtainBuffer calls from NativeStorageBuffer and others
	ObtainSyncNs,        // SynchronizeBuffer (tracker walk + UploadCopies when dirty)
	ObtainWriteMarks,    // is_written binds
	ObtainWriteMarkNs,   // m_gpu_modified_ranges.Add + color-metadata invalidation on writes
	ObtainStreamHits,    // Small read-only binds served by an existing stream copy this tick
	ObtainStreamUploads, // Small read-only binds copied into the stream buffer
	ObtainStreamNs,      // Stream Map + CopySparseMemory + Commit on those uploads
	ObtainUploadBatches, // Non-empty UploadCopies batches issued by SynchronizeBuffer
	ObtainUploadRegions, // vk::BufferCopy regions across those batches
	ObtainUploadBytes,   // Unaligned source bytes across those regions
	ObtainStageNs,       // Staging Map + CopySparseMemory + Commit (or temporary upload buffer)
	ObtainCmdNs,         // EndRendering + two pipeline barriers + vkCmdCopyBuffer per batch
	ObtainReadUploadBatches,  // is_written=false batches within ObtainUploadBatches
	ObtainReadUploadBytes,    // is_written=false bytes within ObtainUploadBytes
	ObtainWriteUploadBatches, // is_written=true batches within ObtainUploadBatches
	ObtainWriteUploadBytes,   // is_written=true bytes within ObtainUploadBytes
	WriteHoldUnchangedPages,  // Held re-binds skipped by exact comparison with the last upload
	WriteHoldUnchangedBytes,  // Page-aligned bytes not re-sent on those unchanged re-binds
	WriteHoldChangedPages,    // Held binds that sent bytes (seeded snapshot or byte diff)
	WriteHoldNoSnapshot,      // Held binds without a pool slot (blind re-upload fallback)
	Count
};

enum class ReadOrigin : uint8_t {
	Fault,
	Specialization,
	VertexInput,
	IndirectArgs,
	ImageHeap,
	TextureView,
	Unmap,
	HostInvalidate,
	TexExpand,
	IndirectDispatch,
	IndirectDrawCount,
	NumInstancesRead,
	SrtWalker,
	Other,
};

enum class SubmitOrigin : uint8_t {
	Download,
	GuestSlice,
	Flip,
	WriteBack,
	Finish,
	Swapchain,
	Other,
};

namespace Detail {
inline std::atomic<bool>     g_enabled {false};
inline std::atomic<uint64_t> g_counters[static_cast<int>(Counter::Count)] {};
inline std::atomic<uint64_t> g_peaks[static_cast<int>(Peak::Count)] {};
inline std::atomic<bool>       g_fault_enabled {false};
inline std::atomic<uint64_t>   g_fault_counters[static_cast<int>(FaultCounter::Count)] {};
inline thread_local ReadOrigin   t_read_origin   = ReadOrigin::Other;
inline thread_local SubmitOrigin t_submit_origin = SubmitOrigin::Other;
struct DirtyWriterInfo {
	uint64_t vaddr = 0;
	uint64_t size  = 0;
	uint64_t tick  = 0;
	uint64_t tag   = 0;
	char     kind  = 'U';
};
struct DirtyReadInfo {
	uint64_t                        vaddr        = 0;
	uint64_t                        size         = 0;
	uint64_t                        dirty_begin  = 0;
	uint64_t                        dirty_end    = 0;
	uint32_t                        writer_count = 0;
	std::array<DirtyWriterInfo, 4>  writers {};
	bool                            sampled      = false;
};
struct FaultCallSite {
	uint64_t rip           = 0;
	uint64_t vaddr         = 0;
	uint32_t tid           = 0;
	bool     on_gpu_thread = false;
	char     access        = 'r';
};
struct FaultReadSample {
	FaultCallSite           site {};
	bool                    near_ok = false;
	std::array<uint32_t, 4> near {};
	DirtyReadInfo           last {};
};
struct FaultSampleSlot {
	std::atomic<uint32_t> state {0}; // 0 free, 1 filling, 2 ready, 3 draining
	FaultReadSample       sample {};
};
inline thread_local DirtyReadInfo     t_last_dirty_read {};
inline thread_local FaultCallSite     t_fault_call_site {};
inline std::atomic<uint32_t>          g_srt_samples {0};
inline std::atomic<uint32_t>          g_dispatch_samples {0};
inline std::atomic<uint32_t>          g_fault_samples {0};
inline std::array<FaultSampleSlot, 8> g_fault_read_slots {};
using GuestCodeDescriber = void (*)(uint64_t rip, char* out, size_t cap) noexcept;
inline std::atomic<GuestCodeDescriber> g_guest_code_describer {nullptr};
} // namespace Detail

inline void SetGuestCodeDescriber(Detail::GuestCodeDescriber describer) noexcept {
	Detail::g_guest_code_describer.store(describer, std::memory_order_release);
}

inline bool DescribeGuestCode(uint64_t rip, char* out, size_t cap) noexcept {
	if (out == nullptr || cap == 0) {
		return false;
	}
	out[0] = '\0';
	const auto describer = Detail::g_guest_code_describer.load(std::memory_order_acquire);
	if (describer == nullptr) {
		return false;
	}
	describer(rip, out, cap);
	return out[0] != '\0';
}


[[nodiscard]] inline bool FaultTraceEnabled() noexcept {
	return Detail::g_fault_enabled.load(std::memory_order_relaxed);
}

inline void SetFaultTraceEnabled(bool enabled) noexcept {
	Detail::g_fault_enabled.store(enabled, std::memory_order_relaxed);
}

inline void AddFault(FaultCounter counter, uint64_t value = 1) noexcept {
	if (!FaultTraceEnabled()) {
		return;
	}
	Detail::g_fault_counters[static_cast<int>(counter)].fetch_add(value, std::memory_order_relaxed);
}

class ScopedFaultCallSite final {
public:
	ScopedFaultCallSite(uint64_t rip, uint64_t vaddr, uint32_t tid, bool on_gpu_thread,
	                    char access) noexcept
	    : m_previous(Detail::t_fault_call_site) {
		if (FaultTraceEnabled()) {
			Detail::t_fault_call_site = {rip, vaddr, tid, on_gpu_thread, access};
		}
	}
	~ScopedFaultCallSite() noexcept { Detail::t_fault_call_site = m_previous; }
	ScopedFaultCallSite(const ScopedFaultCallSite&)            = delete;
	ScopedFaultCallSite& operator=(const ScopedFaultCallSite&) = delete;

private:
	Detail::FaultCallSite m_previous;
};

class ScopedReadOrigin final {
public:
	// Always save/set/restore TLS: config load/shutdown can flip g_fault_enabled mid-scope.
	explicit ScopedReadOrigin(ReadOrigin origin) noexcept
	    : m_previous(Detail::t_read_origin) {
		Detail::t_read_origin = origin;
	}
	~ScopedReadOrigin() noexcept { Detail::t_read_origin = m_previous; }
	ScopedReadOrigin(const ScopedReadOrigin&)            = delete;
	ScopedReadOrigin& operator=(const ScopedReadOrigin&) = delete;

private:
	ReadOrigin m_previous;
};

[[nodiscard]] inline ReadOrigin CurrentReadOrigin() noexcept {
	return Detail::t_read_origin;
}

class ScopedSubmitOrigin final {
public:
	explicit ScopedSubmitOrigin(SubmitOrigin origin) noexcept
	    : m_previous(Detail::t_submit_origin) {
		Detail::t_submit_origin = origin;
	}
	~ScopedSubmitOrigin() noexcept { Detail::t_submit_origin = m_previous; }
	ScopedSubmitOrigin(const ScopedSubmitOrigin&)            = delete;
	ScopedSubmitOrigin& operator=(const ScopedSubmitOrigin&) = delete;

private:
	SubmitOrigin m_previous;
};

[[nodiscard]] inline FaultCounter DownloadSemaOriginCounter(ReadOrigin origin) noexcept {
	switch (origin) {
		case ReadOrigin::Fault: return FaultCounter::DownloadSemaFaultNs;
		case ReadOrigin::IndirectDispatch: return FaultCounter::DownloadSemaDispatchNs;
		case ReadOrigin::SrtWalker: return FaultCounter::DownloadSemaWalkerNs;
		default: return FaultCounter::DownloadSemaOtherNs;
	}
}

inline void AddOriginSubmit() noexcept {
	if (!FaultTraceEnabled()) {
		return;
	}
	FaultCounter counter = FaultCounter::SubmitOther;
	switch (Detail::t_submit_origin) {
		case SubmitOrigin::Download: counter = FaultCounter::SubmitDownload; break;
		case SubmitOrigin::GuestSlice: counter = FaultCounter::SubmitGuestSlice; break;
		case SubmitOrigin::Flip: counter = FaultCounter::SubmitFlip; break;
		case SubmitOrigin::WriteBack: counter = FaultCounter::SubmitWriteBack; break;
		case SubmitOrigin::Finish: counter = FaultCounter::SubmitFinish; break;
		case SubmitOrigin::Swapchain: counter = FaultCounter::SubmitSwapchain; break;
		case SubmitOrigin::Other: break;
	}
	AddFault(counter);
}

inline void AddOriginDownload() noexcept {
	if (!FaultTraceEnabled()) {
		return;
	}
	FaultCounter counter = FaultCounter::OriginOther;
	switch (Detail::t_read_origin) {
		case ReadOrigin::Fault: counter = FaultCounter::OriginFault; break;
		case ReadOrigin::Specialization: counter = FaultCounter::OriginSpec; break;
		case ReadOrigin::VertexInput: counter = FaultCounter::OriginVertex; break;
		case ReadOrigin::IndirectArgs: counter = FaultCounter::OriginIndirect; break;
		case ReadOrigin::ImageHeap: counter = FaultCounter::OriginImageHeap; break;
		case ReadOrigin::TextureView: counter = FaultCounter::OriginTexView; break;
		case ReadOrigin::Unmap: counter = FaultCounter::OriginUnmap; break;
		case ReadOrigin::HostInvalidate: counter = FaultCounter::OriginHostInvalidate; break;
		case ReadOrigin::TexExpand: counter = FaultCounter::OriginTexExpand; break;
		case ReadOrigin::IndirectDispatch: counter = FaultCounter::OriginIndirectDispatch; break;
		case ReadOrigin::IndirectDrawCount: counter = FaultCounter::OriginIndirectDrawCount; break;
		case ReadOrigin::NumInstancesRead: counter = FaultCounter::OriginNumInstances; break;
		case ReadOrigin::SrtWalker: counter = FaultCounter::OriginSrtWalker; break;
		case ReadOrigin::Other: break;
	}
	AddFault(counter);
}

// Records the exact-read request and GPU-dirty bounds before DownloadBufferMemory consumes
// them.
inline void RecordDirtyRead(uint64_t vaddr, uint64_t size, uint64_t begin, uint64_t end) noexcept {
	if (!FaultTraceEnabled()) {
		return;
	}
	Detail::t_last_dirty_read = {};
	Detail::t_last_dirty_read.vaddr       = vaddr;
	Detail::t_last_dirty_read.size        = size;
	Detail::t_last_dirty_read.dirty_begin = begin;
	Detail::t_last_dirty_read.dirty_end   = end;
}

// Appends a covering GPU-write bind after RecordDirtyRead for the same exact read.
inline void AddDirtyWriter(uint64_t vaddr, uint64_t size, uint64_t tick, char kind = 'U',
                           uint64_t tag = 0) noexcept {
	if (!FaultTraceEnabled()) {
		return;
	}
	auto& info = Detail::t_last_dirty_read;
	if (info.vaddr == 0 || info.writer_count >= info.writers.size()) {
		return;
	}
	info.writers[info.writer_count++] = {vaddr, size, tick, tag, kind};
}

[[nodiscard]] inline Detail::DirtyReadInfo LastDirtyRead() noexcept {
	return Detail::t_last_dirty_read;
}

// Bounded per 5 s interval so loading screens do not exhaust the sample before gameplay, and
// skips reads already cleaned by a neighboring coalesced window.
[[nodiscard]] inline bool TakeReadbackSample(ReadOrigin origin, uint64_t vaddr,
                                             uint64_t size) noexcept {
	if (!FaultTraceEnabled()) {
		return false;
	}
	if (origin != ReadOrigin::SrtWalker && origin != ReadOrigin::IndirectDispatch) {
		return false;
	}
	const auto& last = Detail::t_last_dirty_read;
	if (last.vaddr != vaddr || last.size != size || last.dirty_end <= last.dirty_begin ||
	    last.sampled) {
		return false;
	}
	// A later clean read of the same (vaddr, size) must not resample this dirty read.
	Detail::t_last_dirty_read.sampled = true;
	auto& quota =
	    origin == ReadOrigin::SrtWalker ? Detail::g_srt_samples : Detail::g_dispatch_samples;
	constexpr uint32_t kLimit = 6;
	auto               count  = quota.load(std::memory_order_relaxed);
	while (count < kLimit) {
		if (quota.compare_exchange_weak(count, count + 1, std::memory_order_relaxed)) {
			return true;
		}
	}
	return false;
}

// Lock-free POD handoff out of the access-violation path; symbolization runs outside it.
inline void PublishFaultReadSample(Detail::FaultReadSample sample) noexcept {
	// Only real GPU-dirty readbacks consume the quota; CPU-clean write faults never wait here.
	if (!FaultTraceEnabled() || sample.site.vaddr == 0 ||
	    sample.last.dirty_end <= sample.last.dirty_begin) {
		return;
	}
	constexpr uint32_t kLimit = 6;
	auto               count  = Detail::g_fault_samples.load(std::memory_order_relaxed);
	for (;;) {
		if (count >= kLimit) {
			return;
		}
		if (Detail::g_fault_samples.compare_exchange_weak(count, count + 1,
		                                                  std::memory_order_relaxed)) {
			break;
		}
	}
	for (auto& slot: Detail::g_fault_read_slots) {
		uint32_t expected = 0;
		if (!slot.state.compare_exchange_strong(expected, 1, std::memory_order_acq_rel)) {
			continue;
		}
		slot.sample = std::move(sample);
		slot.state.store(2, std::memory_order_release);
		return;
	}
}

template <typename Func>
inline void DrainFaultReadSamples(Func&& func) {
	for (auto& slot: Detail::g_fault_read_slots) {
		uint32_t expected = 2;
		if (!slot.state.compare_exchange_strong(expected, 3, std::memory_order_acq_rel)) {
			continue;
		}
		func(slot.sample);
		slot.state.store(0, std::memory_order_release);
	}
}

// Drains the interval totals for the GPU thread's periodic report.
inline bool TakeFaultSnapshot(uint64_t* out) noexcept {
	Detail::g_srt_samples.store(0, std::memory_order_relaxed);
	Detail::g_dispatch_samples.store(0, std::memory_order_relaxed);
	Detail::g_fault_samples.store(0, std::memory_order_relaxed);
	bool any = false;
	for (size_t i = 0; i < static_cast<size_t>(FaultCounter::Count); ++i) {
		out[i] = Detail::g_fault_counters[i].exchange(0, std::memory_order_relaxed);
		any    = any || out[i] != 0;
	}
	return any;
}

class ScopedFaultTimer final {
public:
	explicit ScopedFaultTimer(FaultCounter duration,
	                          FaultCounter mirror = FaultCounter::Count) noexcept
	    : m_duration(duration), m_mirror(mirror),
	      m_start(duration != FaultCounter::Count && FaultTraceEnabled()
	                  ? std::chrono::steady_clock::now()
	                  : std::chrono::steady_clock::time_point {}) {}
	~ScopedFaultTimer() noexcept {
		if (m_start == std::chrono::steady_clock::time_point {}) {
			return;
		}
		const auto ns = static_cast<uint64_t>(
		    std::chrono::duration_cast<std::chrono::nanoseconds>(
		        std::chrono::steady_clock::now() - m_start)
		        .count());
		AddFault(m_duration, ns);
		if (m_mirror != FaultCounter::Count) {
			AddFault(m_mirror, ns);
		}
	}
	ScopedFaultTimer(const ScopedFaultTimer&)            = delete;
	ScopedFaultTimer& operator=(const ScopedFaultTimer&) = delete;

private:
	FaultCounter                          m_duration;
	FaultCounter                          m_mirror;
	std::chrono::steady_clock::time_point m_start;
};

[[nodiscard]] inline bool Enabled() noexcept {
	return Detail::g_enabled.load(std::memory_order_relaxed);
}

inline void SetEnabled(bool enabled) noexcept {
	Detail::g_enabled.store(enabled, std::memory_order_relaxed);
}

inline void Add(Counter counter, uint64_t value = 1) noexcept {
	if (!Enabled()) {
		return;
	}
	Detail::g_counters[static_cast<int>(counter)].fetch_add(value, std::memory_order_relaxed);
}

class ScopedTimer final {
public:
	explicit ScopedTimer(Counter duration): ScopedTimer(Counter::Count, duration) {}
	ScopedTimer(Counter count, Counter duration, Peak peak = Peak::Count)
	    : m_count(count), m_duration(duration), m_peak(peak),
	      m_start(Enabled() ? std::chrono::steady_clock::now()
	                        : std::chrono::steady_clock::time_point {}) {}
	~ScopedTimer() {
		if (m_start == std::chrono::steady_clock::time_point {} || !Enabled()) {
			return;
		}
		const auto elapsed =
		    static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(
		                              std::chrono::steady_clock::now() - m_start)
		                              .count());
		if (m_count != Counter::Count) {
			Add(m_count);
		}
		Add(m_duration, elapsed);
		if (m_peak != Peak::Count) {
			auto& peak     = Detail::g_peaks[static_cast<int>(m_peak)];
			auto  previous = peak.load(std::memory_order_relaxed);
			while (previous < elapsed &&
			       !peak.compare_exchange_weak(previous, elapsed, std::memory_order_relaxed)) {
			}
		}
	}
	ScopedTimer(const ScopedTimer&)            = delete;
	ScopedTimer& operator=(const ScopedTimer&) = delete;

private:
	Counter                               m_count;
	Counter                               m_duration;
	Peak                                  m_peak;
	std::chrono::steady_clock::time_point m_start;
};

[[nodiscard]] inline uint64_t Get(Counter counter) noexcept {
	return Detail::g_counters[static_cast<int>(counter)].load(std::memory_order_relaxed);
}

[[nodiscard]] inline uint64_t Get(Peak peak) noexcept {
	return Detail::g_peaks[static_cast<int>(peak)].load(std::memory_order_relaxed);
}

} // namespace Common::DebugCounters

#endif /* KYTY_COMMON_DEBUG_COUNTERS_H_ */
