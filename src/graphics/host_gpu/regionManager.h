#ifndef EMULATOR_SRC_GRAPHICS_HOST_GPU_REGIONMANAGER_H_
#define EMULATOR_SRC_GRAPHICS_HOST_GPU_REGIONMANAGER_H_

#include "common/assert.h"
#include "common/debugCounters.h"
#include "graphics/host_gpu/pageManager.h"
#include "graphics/host_gpu/regionDefinitions.h"
#include "graphics/host_gpu/writeHoldSnapshotPool.h"

#include <array>
#include <atomic>
#include <cstring>
#include <mutex>
#include <utility>

#if defined(_MSC_VER)
#include <intrin.h>
#elif defined(__x86_64__)
#include <xmmintrin.h>
#endif

#if KYTY_PLATFORM == KYTY_PLATFORM_WINDOWS
#include <windows.h>
#undef MemoryBarrier
#elif defined(__APPLE__)
#include <pthread.h>
#elif defined(__linux__)
#include <sys/syscall.h>
#include <unistd.h>
#endif

namespace Libs::Graphics {

class TrackingSpinLock final {
public:
	void lock() noexcept {
		const auto thread = CurrentThread();
		while (m_lock.test_and_set(std::memory_order_acquire)) {
			EXIT_NOT_IMPLEMENTED(m_owner.load(std::memory_order_relaxed) == thread);
			// Wait on reads, so the holder's cache line is not written until the lock is free.
			while (m_lock.test(std::memory_order_relaxed)) {
#if defined(__x86_64__) || defined(_M_X64)
				_mm_pause();
#elif defined(_M_ARM64)
				__yield();
#elif defined(__aarch64__)
				asm volatile("yield");
#endif
			}
		}
		m_owner.store(thread, std::memory_order_relaxed);
	}
	void unlock() noexcept {
		EXIT_NOT_IMPLEMENTED(m_owner.load(std::memory_order_relaxed) != CurrentThread());
		m_owner.store(0, std::memory_order_relaxed);
		m_lock.clear(std::memory_order_release);
	}

private:
	static uint32_t CurrentThread() noexcept {
#if KYTY_PLATFORM == KYTY_PLATFORM_WINDOWS
		return GetCurrentThreadId();
#elif defined(__APPLE__)
		// mach thread port is a nonzero per-thread id (0 is the "no owner" sentinel).
		static thread_local const uint32_t tid =
		    static_cast<uint32_t>(pthread_mach_thread_np(pthread_self()));
		return tid;
#elif defined(__linux__)
		static thread_local const uint32_t tid = static_cast<uint32_t>(::syscall(SYS_gettid));
		return tid;
#else
		EXIT("region tracking thread identity is unsupported on this platform\n");
#endif
	}

	std::atomic_flag     m_lock = ATOMIC_FLAG_INIT;
	std::atomic_uint32_t m_owner {0};
};

static_assert(std::atomic_uint32_t::is_always_lock_free);

class RegionManager final {
public:
	// Pages rewritten right after this many read-only uploads stay CPU-dirty and writable for a
	// bounded number of uploads instead of paying a write fault + two mprotects every bind.
	static constexpr uint16_t kWriteHoldFaults  = 3;
	static constexpr uint16_t kWriteHoldUploads = 128;

private:
	// Below kHoldBit: consecutive fast write faults. Otherwise held, with uploads left in low bits.
	static constexpr uint16_t kHoldBit = 0x8000;
	static_assert(kWriteHoldFaults < kHoldBit && kWriteHoldUploads < kHoldBit);

public:
	RegionManager(PageManager& page_manager, WriteHoldSnapshotPool& snapshot_pool,
	              uint64_t cpu_addr)
	    : m_page_manager(page_manager), m_snapshot_pool(snapshot_pool), m_cpu_addr(cpu_addr) {
		m_cpu_dirty.Fill();
	}

	KYTY_CLASS_NO_COPY(RegionManager);

	template <DirtySource source>
	[[nodiscard]] bool IsModified(uint64_t offset, uint64_t size) const {
		const auto [start, end] = GetPageRange(offset, size);
		return GetBits<source>().Any(start, end);
	}

	template <DirtySource source, bool enable>
	void ChangeState(uint64_t offset, uint64_t size) {
		const auto [start, end] = GetPageRange(offset, size);
		if constexpr (source == DirtySource::Cpu && enable) {
			if (m_gpu_dirty.Any(start, end)) {
				EXIT("CPU dirty state conflicts with GPU dirty state\n");
			}
		}
		auto&      bits = GetBits<source>();
		RegionBits changed = enable ? RegionBits(~bits, start, end) : RegionBits(bits, start, end);
		if constexpr (enable) {
			bits.SetRange(start, end);
		} else {
			bits.UnsetRange(start, end);
		}
		if constexpr (source == DirtySource::Cpu) {
			UpdateProtection<!enable, false>(changed);
		} else {
			UpdateProtection<enable, true>(changed);
		}
	}

	// Called under lock after a CPU-clean write fault released this region's write watch.
	void NoteWriteFault(uint64_t offset, uint64_t size) noexcept {
		using Common::DebugCounters::FaultCounter;
		const auto [start, end] = GetPageRange(offset, size);
		for (size_t page = start; page < end; ++page) {
			auto& state = m_write_state[page];
			if (state >= kHoldBit) {
				state = kHoldBit | kWriteHoldUploads;
			} else if (++state >= kWriteHoldFaults) {
				EXIT_IF(m_snapshot_valid.Get(page));
				state = kHoldBit | kWriteHoldUploads;
				m_write_held.Set(page);
				Common::DebugCounters::AddFault(FaultCounter::WriteHoldEntered);
			}
		}
	}

	// GPU writes must leave CPU-clean ownership and restore a single ordinary write watcher.
	void ClearWriteHold(uint64_t offset, uint64_t size) noexcept {
		const auto [start, end] = GetPageRange(offset, size);
		if (!m_write_held.Any(start, end)) {
			return;
		}
		for (size_t page = start; page < end; ++page) {
			if (m_write_held.Get(page)) {
				m_write_held.Unset(page);
				m_write_state[page] = 0;
				ReleaseSnapshot(page);
			}
		}
	}

	// Read-only upload: held pages accept silent CPU stores (no write fault), so each bind compares
	// against the exact byte snapshot of the last upload in this hold episode. Unchanged pages skip
	// re-sending but still spend their bounded upload budget before write watch is re-armed.
	template <typename Func>
	void ForEachReadUploadRange(uint64_t offset, uint64_t size, Func&& func) {
		using Common::DebugCounters::FaultCounter;
		const auto [start, end] = GetPageRange(offset, size);
		if (!m_cpu_dirty.Any(start, end)) {
			return;
		}
		RegionBits mask(m_cpu_dirty, start, end);
		RegionBits rewatch(mask, start, end);
		RegionBits send(mask, start, end);
		if (m_write_held.Any(start, end)) {
			for (const auto [first, last]: mask) {
				for (size_t page = first; page < last; ++page) {
					if (!m_write_held.Get(page)) {
						continue;
					}
					const auto* src = reinterpret_cast<const uint8_t*>(
					    m_cpu_addr + page * TRACKER_PAGE_SIZE);
					if (m_snapshot_valid.Get(page)) {
						auto* snapshot = m_snapshot_pool.Data(m_snapshot_slot[page]);
						if (std::memcmp(snapshot, src, TRACKER_PAGE_SIZE) == 0) {
							send.Unset(page);
							Common::DebugCounters::AddFault(
							    FaultCounter::WriteHoldUnchangedPages);
							Common::DebugCounters::AddFault(
							    FaultCounter::WriteHoldUnchangedBytes, TRACKER_PAGE_SIZE);
						} else {
							std::memcpy(snapshot, src, TRACKER_PAGE_SIZE);
							Common::DebugCounters::AddFault(FaultCounter::WriteHoldChangedPages);
						}
					} else if (const uint32_t slot = m_snapshot_pool.Acquire();
					           slot != WriteHoldSnapshotPool::kInvalidSlot) {
						std::memcpy(m_snapshot_pool.Data(slot), src, TRACKER_PAGE_SIZE);
						m_snapshot_slot[page] = slot;
						m_snapshot_valid.Set(page);
						Common::DebugCounters::AddFault(FaultCounter::WriteHoldChangedPages);
					} else {
						Common::DebugCounters::AddFault(FaultCounter::WriteHoldNoSnapshot);
					}
					auto& state = m_write_state[page];
					EXIT_IF(state <= kHoldBit);
					if (--state == kHoldBit) {
						// Either this bind sends the page or the GPU already holds identical
						// bytes, so clearing CPU-dirty and re-arming write watch is exact.
						m_write_held.Unset(page);
						ReleaseSnapshot(page);
						state = kWriteHoldFaults - 1;
						Common::DebugCounters::AddFault(FaultCounter::WriteHoldExpired);
					} else {
						rewatch.Unset(page);
						Common::DebugCounters::AddFault(FaultCounter::WriteHoldKept);
					}
				}
			}
		}
		for (const auto [first, last]: rewatch) {
			m_cpu_dirty.UnsetRange(first, last);
			Common::DebugCounters::AddFault(FaultCounter::UploadRewatchRanges);
			Common::DebugCounters::AddFault(FaultCounter::UploadRewatchBytes,
			                                (last - first) * TRACKER_PAGE_SIZE);
		}
		UpdateProtection<true, false>(rewatch);
		for (const auto [first, last]: send) {
			func(m_cpu_addr + first * TRACKER_PAGE_SIZE, (last - first) * TRACKER_PAGE_SIZE);
		}
	}

	template <DirtySource source, bool clear, typename Func>
	void ForEachModifiedRange(uint64_t offset, uint64_t size, Func&& func) {
		const auto [start, end] = GetPageRange(offset, size);
		auto&      bits         = GetBits<source>();
		if (!bits.Any(start, end)) {
			return;
		}
		RegionBits mask(bits, start, end);
		if constexpr (clear) {
			bits.UnsetRange(start, end);
			if constexpr (source == DirtySource::Cpu) {
				UpdateProtection<true, false>(mask);
			} else {
				UpdateProtection<false, true>(mask);
			}
		}
		for (const auto [first, last]: mask) {
			func(m_cpu_addr + first * TRACKER_PAGE_SIZE, (last - first) * TRACKER_PAGE_SIZE);
		}
	}

	TrackingSpinLock lock;

private:
	void ReleaseSnapshot(size_t page) noexcept {
		if (m_snapshot_valid.Get(page)) {
			m_snapshot_pool.Release(m_snapshot_slot[page]);
			m_snapshot_valid.Unset(page);
		}
	}

	// CPU-dirty pages are not write-watched; GPU-dirty pages are read-watched.
	template <bool track, bool is_read>
	void UpdateProtection(RegionBits& changed) {
		if (!changed.None()) {
			m_page_manager.UpdatePageWatchersForRegion<track, is_read>(m_cpu_addr, changed);
		}
	}

	template <DirtySource source>
	RegionBits& GetBits() {
		if constexpr (source == DirtySource::Cpu) {
			return m_cpu_dirty;
		} else {
			return m_gpu_dirty;
		}
	}

	template <DirtySource source>
	const RegionBits& GetBits() const {
		if constexpr (source == DirtySource::Cpu) {
			return m_cpu_dirty;
		} else {
			return m_gpu_dirty;
		}
	}

	[[nodiscard]] static std::pair<size_t, size_t> GetPageRange(uint64_t offset, uint64_t size) {
		return {static_cast<size_t>(offset / TRACKER_PAGE_SIZE),
		        static_cast<size_t>((offset + size + TRACKER_PAGE_SIZE - 1) / TRACKER_PAGE_SIZE)};
	}

	PageManager&           m_page_manager;
	WriteHoldSnapshotPool& m_snapshot_pool;
	uint64_t               m_cpu_addr = 0;
	RegionBits             m_cpu_dirty;
	RegionBits             m_gpu_dirty;
	RegionBits             m_write_held;
	RegionBits             m_snapshot_valid;
	std::array<uint16_t, TRACKER_REGION_PAGES> m_write_state {};
	std::array<uint32_t, TRACKER_REGION_PAGES> m_snapshot_slot {};
};

} // namespace Libs::Graphics

#endif // EMULATOR_SRC_GRAPHICS_HOST_GPU_REGIONMANAGER_H_
