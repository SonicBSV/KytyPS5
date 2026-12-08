#ifndef EMULATOR_SRC_GRAPHICS_HOST_GPU_RENDERER_DEBUGOPWINDOW_H_
#define EMULATOR_SRC_GRAPHICS_HOST_GPU_RENDERER_DEBUGOPWINDOW_H_

#include <cstddef>
#include <cstdint>
#include <deque>
#include <string>
#include <utility>
#include <vector>

namespace Libs::Graphics {

inline constexpr size_t kDebugHeadOps = 24;
inline constexpr size_t kDebugTailOps = 40;

// Bounded per-tick op window for --gpu-stall-trace. Keeping only the first ops drops the tail of
// a submission, where a hung pass usually sits before the frame's final draws; a 12-op head also
// missed op 16 (depthPrePass:Foreground) in a UFC 6 Xid-109 tick. Up to 64 ops stay contiguous;
// longer ticks keep the first 24 and last 40 with the tail's true starting index.
class DebugOpWindow {
public:
	struct Snapshot {
		uint32_t                 total      = 0;
		uint32_t                 tail_first = 0;
		std::vector<std::string> head;
		std::deque<std::string>  tail;
		std::string              last;
	};

	void Reset() {
		m_head.clear();
		m_tail.clear();
		m_last.clear();
		m_total = 0;
	}

	void Add(std::string op) {
		const uint32_t index = m_total++;
		m_last = op;
		if (index < kDebugHeadOps) {
			m_head.push_back(std::move(op));
			return;
		}
		if (m_tail.size() == kDebugTailOps) {
			m_tail.pop_front();
		}
		m_tail.push_back(std::move(op));
	}

	[[nodiscard]] Snapshot Take() {
		Snapshot out;
		out.total = m_total;
		out.last  = std::move(m_last);
		out.head  = std::move(m_head);
		out.tail  = std::move(m_tail);
		const auto kept = out.head.size() + out.tail.size();
		out.tail_first = m_total > kept ? m_total - static_cast<uint32_t>(out.tail.size())
		                                : static_cast<uint32_t>(out.head.size());
		Reset();
		return out;
	}

private:
	uint32_t                 m_total = 0;
	std::vector<std::string> m_head;
	std::deque<std::string>  m_tail;
	std::string              m_last;
};

} // namespace Libs::Graphics

#endif // EMULATOR_SRC_GRAPHICS_HOST_GPU_RENDERER_DEBUGOPWINDOW_H_
