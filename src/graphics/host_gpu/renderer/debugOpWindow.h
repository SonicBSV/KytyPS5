#ifndef EMULATOR_SRC_GRAPHICS_HOST_GPU_RENDERER_DEBUGOPWINDOW_H_
#define EMULATOR_SRC_GRAPHICS_HOST_GPU_RENDERER_DEBUGOPWINDOW_H_

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string_view>

namespace Libs::Graphics {

inline constexpr size_t kDebugHeadOps       = 24;
inline constexpr size_t kDebugTailOps       = 104;
inline constexpr size_t kDebugOpTextBytes   = 160;
inline constexpr size_t kDebugRetainedOps   = kDebugHeadOps + kDebugTailOps;

struct DebugOpText {
	std::array<char, kDebugOpTextBytes> text {};
	uint16_t                            size = 0;

	void Assign(std::string_view value) noexcept {
		const auto length = std::min(value.size(), kDebugOpTextBytes - 1u);
		if (value.size() > length) {
			constexpr std::string_view suffix = "...";
			const auto prefix_size = length - suffix.size();
			std::memcpy(text.data(), value.data(), prefix_size);
			std::memcpy(text.data() + prefix_size, suffix.data(), suffix.size());
		} else if (length != 0) {
			std::memcpy(text.data(), value.data(), length);
		}
		text[length] = '\0';
		size        = static_cast<uint16_t>(length);
	}

	[[nodiscard]] std::string_view View() const noexcept { return {text.data(), size}; }
};

// Fixed per-tick storage keeps the first 24 and last 104 ops. A 126-op tick is contiguous;
// longer ticks retain a bounded head and tail. Adding a dispatch never allocates or logs.
class DebugOpWindow {
public:
	struct Snapshot {
		uint32_t                                   total      = 0;
		uint32_t                                   head_count = 0;
		uint32_t                                   tail_first = 0;
		uint32_t                                   tail_count = 0;
		size_t                                     tail_start = 0;
		std::array<DebugOpText, kDebugHeadOps>     head {};
		std::array<DebugOpText, kDebugTailOps>     tail {};
		DebugOpText                                last {};

		[[nodiscard]] const DebugOpText& TailAt(size_t index) const noexcept {
			return tail[(tail_start + index) % kDebugTailOps];
		}
	};

	void Reset() noexcept {
		m_total      = 0;
		m_head_count = 0;
		m_tail_count = 0;
		m_tail_next  = 0;
	}

	void Add(std::string_view op) noexcept {
		const uint32_t index = m_total++;
		m_last.Assign(op);
		if (index < kDebugHeadOps) {
			m_head[index].Assign(op);
			++m_head_count;
			return;
		}
		m_tail[m_tail_next].Assign(op);
		m_tail_next = (m_tail_next + 1u) % kDebugTailOps;
		if (m_tail_count < kDebugTailOps) {
			++m_tail_count;
		}
	}

	[[nodiscard]] Snapshot Take() noexcept {
		Snapshot out;
		out.total      = m_total;
		out.head_count = m_head_count;
		out.tail_count = m_tail_count;
		out.tail_first = m_total - m_tail_count;
		out.tail_start = m_tail_count == kDebugTailOps ? m_tail_next : 0;
		out.head       = m_head;
		out.tail       = m_tail;
		out.last       = m_last;
		Reset();
		return out;
	}

private:
	uint32_t                                m_total      = 0;
	uint32_t                                m_head_count = 0;
	uint32_t                                m_tail_count = 0;
	size_t                                  m_tail_next  = 0;
	std::array<DebugOpText, kDebugHeadOps>  m_head {};
	std::array<DebugOpText, kDebugTailOps>  m_tail {};
	DebugOpText                             m_last {};
};

} // namespace Libs::Graphics

#endif // EMULATOR_SRC_GRAPHICS_HOST_GPU_RENDERER_DEBUGOPWINDOW_H_
