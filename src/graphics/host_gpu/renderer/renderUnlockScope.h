#ifndef EMULATOR_SRC_GRAPHICS_HOST_GPU_RENDERER_RENDERUNLOCKSCOPE_H_
#define EMULATOR_SRC_GRAPHICS_HOST_GPU_RENDERER_RENDERUNLOCKSCOPE_H_

#include "common/common.h"
#include "common/threads.h"

namespace Libs::Graphics {

// Installed only where the caller holds RenderContext::GetMutex() exactly once (direct/indirect
// CS dispatch). Pure shader translation/Vulkan creation may then drop that mutex so VideoOut
// PrepareFrame is not blocked behind a slow driver compile, while guest-memory materialization,
// cache maps and CheckpointDriverCache/Save stay strictly under the mutex. Common::Mutex is
// recursive, so this must never be installed inside an outer renderer lock.
class RendererUnlockSlot {
public:
	class Scope {
	public:
		Scope(RendererUnlockSlot& slot, Common::Mutex& held) noexcept
		    : m_slot(slot), m_previous(slot.m_mutex) {
			m_slot.m_mutex = &held;
		}
		~Scope() { m_slot.m_mutex = m_previous; }

		KYTY_CLASS_NO_COPY(Scope);

	private:
		RendererUnlockSlot& m_slot;
		Common::Mutex*      m_previous;
	};

	[[nodiscard]] Common::Mutex* Get() const noexcept { return m_mutex; }

private:
	Common::Mutex* m_mutex = nullptr;
};

// Temporarily releases the slot's held mutex; a null slot (tests, WarmUp, graphics draws) is a
// no-op. Re-locks before any following cache mutation or renderer access.
class ScopedRendererUnlock {
public:
	explicit ScopedRendererUnlock(const RendererUnlockSlot& slot) noexcept
	    : ScopedRendererUnlock(slot.Get()) {}

	explicit ScopedRendererUnlock(Common::Mutex* mutex) noexcept : m_mutex(mutex) {
		if (m_mutex != nullptr) {
			m_mutex->Unlock();
		}
	}

	~ScopedRendererUnlock() {
		if (m_mutex != nullptr) {
			m_mutex->Lock();
		}
	}

	KYTY_CLASS_NO_COPY(ScopedRendererUnlock);

private:
	Common::Mutex* m_mutex = nullptr;
};

} // namespace Libs::Graphics

#endif // EMULATOR_SRC_GRAPHICS_HOST_GPU_RENDERER_RENDERUNLOCKSCOPE_H_
