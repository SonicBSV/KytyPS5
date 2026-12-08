#ifndef EMULATOR_SRC_GRAPHICS_HOST_GPU_WRITEHOLDSNAPSHOTPOOL_H_
#define EMULATOR_SRC_GRAPHICS_HOST_GPU_WRITEHOLDSNAPSHOTPOOL_H_

#include "common/assert.h"
#include "common/common.h"
#include "graphics/host_gpu/regionDefinitions.h"

#include <array>
#include <cstdint>
#include <cstring>
#include <memory>
#include <mutex>
#include <new>

namespace Libs::Graphics {

// Exact per-page byte copies for write-held pages. Acquired lazily on the upload path (never in
// NoteWriteFault / the guest fault handler) and released without allocation: free slots keep their
// intrusive next link inside the unused page itself. Memory grows only with concurrently held
// pages, not with the number of allocated 4 MiB tracker regions.
class WriteHoldSnapshotPool final {
public:
	static constexpr uint32_t kInvalidSlot = ~uint32_t {0};

	WriteHoldSnapshotPool() = default;
	~WriteHoldSnapshotPool() = default;

	KYTY_CLASS_NO_COPY(WriteHoldSnapshotPool);

	[[nodiscard]] uint32_t Acquire() noexcept {
		{
			std::lock_guard lock(m_mutex);
			if (m_free_head != kInvalidSlot) {
				return PopLocked();
			}
			if (m_chunk_count == kMaxChunks) {
				return kInvalidSlot;
			}
		}

		// Allocate outside the lock; do not zero the whole chunk up front.
		std::unique_ptr<Page[]> chunk(new (std::nothrow) Page[kChunkPages]);
		std::lock_guard       lock(m_mutex);
		if (chunk == nullptr || m_chunk_count == kMaxChunks) {
			return m_free_head != kInvalidSlot ? PopLocked() : kInvalidSlot;
		}
		const uint32_t base = m_chunk_count * kChunkPages;
		m_chunks[m_chunk_count++] = std::move(chunk);
		for (uint32_t i = kChunkPages - 1; i > 0; --i) {
			SetNextFree(base + i, m_free_head);
			m_free_head = base + i;
		}
		++m_in_use;
		if (m_in_use > m_peak_in_use) {
			m_peak_in_use = m_in_use;
		}
		return base;
	}

	void Release(uint32_t slot) noexcept {
		if (slot == kInvalidSlot) {
			return;
		}
		std::lock_guard lock(m_mutex);
		EXIT_IF(m_in_use == 0);
		SetNextFree(slot, m_free_head);
		m_free_head = slot;
		--m_in_use;
	}

	[[nodiscard]] uint8_t* Data(uint32_t slot) noexcept {
		EXIT_IF(slot == kInvalidSlot);
		return PageAt(slot).bytes;
	}

	[[nodiscard]] const uint8_t* Data(uint32_t slot) const noexcept {
		EXIT_IF(slot == kInvalidSlot);
		return PageAt(slot).bytes;
	}

	[[nodiscard]] uint32_t InUse() const noexcept {
		std::lock_guard lock(m_mutex);
		return m_in_use;
	}

	[[nodiscard]] uint32_t PeakInUse() const noexcept {
		std::lock_guard lock(m_mutex);
		return m_peak_in_use;
	}

private:
	static constexpr uint32_t kChunkPages = 256; // 1 MiB per chunk
	static constexpr uint32_t kMaxChunks  = 128; // bounded fallback to blind hold past 128 MiB

	struct alignas(64) Page {
		uint8_t bytes[TRACKER_PAGE_SIZE];
	};
	static_assert(sizeof(Page) == TRACKER_PAGE_SIZE);

	[[nodiscard]] Page& PageAt(uint32_t slot) noexcept {
		return m_chunks[slot / kChunkPages][slot % kChunkPages];
	}

	[[nodiscard]] const Page& PageAt(uint32_t slot) const noexcept {
		return m_chunks[slot / kChunkPages][slot % kChunkPages];
	}

	[[nodiscard]] uint32_t NextFree(uint32_t slot) const noexcept {
		uint32_t next = kInvalidSlot;
		std::memcpy(&next, PageAt(slot).bytes, sizeof(next));
		return next;
	}

	void SetNextFree(uint32_t slot, uint32_t next) noexcept {
		std::memcpy(PageAt(slot).bytes, &next, sizeof(next));
	}

	[[nodiscard]] uint32_t PopLocked() noexcept {
		const uint32_t slot = m_free_head;
		m_free_head         = NextFree(slot);
		++m_in_use;
		if (m_in_use > m_peak_in_use) {
			m_peak_in_use = m_in_use;
		}
		return slot;
	}

	mutable std::mutex                                   m_mutex;
	std::array<std::unique_ptr<Page[]>, kMaxChunks>      m_chunks {};
	uint32_t                                             m_chunk_count = 0;
	uint32_t                                             m_free_head   = kInvalidSlot;
	uint32_t                                             m_in_use      = 0;
	uint32_t                                             m_peak_in_use = 0;
};

} // namespace Libs::Graphics

#endif // EMULATOR_SRC_GRAPHICS_HOST_GPU_WRITEHOLDSNAPSHOTPOOL_H_
