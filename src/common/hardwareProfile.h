#ifndef KYTY_COMMON_HARDWARE_PROFILE_H_
#define KYTY_COMMON_HARDWARE_PROFILE_H_

#include "common/emulatorConfig.h"

#include <cstdint>
#include <string>
#include <utility>

// Hardware-aware performance profiles.
//
// The target machine for these profiles is an Intel Core i7-9700F (8 cores /
// 8 threads, no hyper-threading), 64 GB DDR4 and an NVIDIA GeForce RTX 2080
// Super (Turing, 8 GB VRAM). The same helpers also cover other PCs: the
// profile only depends on the detected CPU vendor, GPU class and VRAM size,
// so it degrades gracefully on AMD/Intel GPUs and on larger cards.
//
// Nothing here touches user data (profile name, folders, audio, controller).
// It only sets performance-related emulator options.
namespace Hardware {

enum class GpuClass { Unknown, Turing, Ampere, AdaLovelace, Blackwell, Rdna, IntelArc };

struct HardwareInfo {
	std::string cpu_name;
	uint32_t    cpu_logical_cores = 0;
	bool        cpu_is_intel      = false;
	bool        cpu_is_amd        = false;

	std::string gpu_name;
	uint32_t    gpu_vendor_id  = 0;
	uint32_t    gpu_device_id  = 0;
	uint64_t    gpu_vram_bytes = 0; // 0 when unknown (e.g. launcher name heuristic missed)
	uint64_t    system_ram_bytes = 0;
	GpuClass    gpu_class        = GpuClass::Unknown;
};

[[nodiscard]] inline bool IsNvidiaVendor(uint32_t vendor_id) {
	return vendor_id == 0x10deu;
}

[[nodiscard]] inline bool IsAmdVendor(uint32_t vendor_id) {
	return vendor_id == 0x1002u;
}

[[nodiscard]] inline bool IsIntelVendor(uint32_t vendor_id) {
	return vendor_id == 0x8086u;
}

// Classify a GPU from its Vulkan vendor/device IDs and device name. The name
// is checked first because it is stable across driver versions; the device ID
// ranges are a fallback for names that do not contain a marketing string.
[[nodiscard]] inline GpuClass ClassifyGpu(uint32_t vendor_id, uint32_t device_id,
                                          const std::string& name) {
	const auto has = [&name](const char* needle) {
		return name.find(needle) != std::string::npos;
	};
	if (IsNvidiaVendor(vendor_id)) {
		if (has("RTX 20") || has("GTX 16")) {
			return GpuClass::Turing;
		}
		if (has("RTX 30")) {
			return GpuClass::Ampere;
		}
		if (has("RTX 40")) {
			return GpuClass::AdaLovelace;
		}
		if (has("RTX 50")) {
			return GpuClass::Blackwell;
		}
		if (device_id >= 0x1e00u && device_id <= 0x1fffu) {
			return GpuClass::Turing; // e.g. RTX 2080 Super is 0x1e82
		}
		if (device_id >= 0x2200u && device_id <= 0x24ffu) {
			return GpuClass::Ampere;
		}
		if (device_id >= 0x2680u && device_id <= 0x28ffu) {
			return GpuClass::AdaLovelace;
		}
		if (device_id >= 0x2900u) {
			return GpuClass::Blackwell;
		}
		return GpuClass::Unknown;
	}
	if (IsAmdVendor(vendor_id)) {
		return GpuClass::Rdna;
	}
	if (IsIntelVendor(vendor_id)) {
		return GpuClass::IntelArc;
	}
	return GpuClass::Unknown;
}

[[nodiscard]] inline bool IsTuringGpu(uint32_t vendor_id, uint32_t device_id,
                                      const std::string& name) {
	return ClassifyGpu(vendor_id, device_id, name) == GpuClass::Turing;
}

[[nodiscard]] inline bool IsTuringClass(GpuClass gpu_class) {
	return gpu_class == GpuClass::Turing;
}

// DLSS presets are 0 (model default) and 1..15 (A..O). Second-generation
// transformer models (presets L/M, DLSS 4.5) need FP8 tensor cores that
// Turing and Ampere do not have, so the model default costs 12-30% on those
// cards. Preset K (11, first-generation transformer) is the recommended
// default there; Ada Lovelace and Blackwell keep the model default.
inline constexpr uint32_t DLSS_PRESET_K = 11;

[[nodiscard]] inline uint32_t RecommendedDlssPreset(GpuClass gpu_class) {
	switch (gpu_class) {
		case GpuClass::Turing:
		case GpuClass::Ampere: return DLSS_PRESET_K;
		default: return 0;
	}
}

// The preset actually used for a feature: an explicit user choice always
// wins, otherwise the class recommendation applies.
[[nodiscard]] inline uint32_t EffectiveDlssPreset(uint32_t configured, GpuClass gpu_class) {
	return configured != 0 ? configured : RecommendedDlssPreset(gpu_class);
}

// Safe output resolution for a VRAM budget. PS5 Pro games upscale to 4K
// internally, so a 4K window on an 8 GB card only adds a downscale pass and
// VRAM pressure. 1080p + DLSS Quality is the 60 fps sweet spot on 8 GB;
// 1440p is safe on 12 GB and above. 4K stays a manual choice.
[[nodiscard]] inline std::pair<uint32_t, uint32_t> RecommendedResolution(uint64_t vram_bytes) {
	if (vram_bytes != 0 && vram_bytes > 12ull * 1024ull * 1024ull * 1024ull) {
		return {2560, 1440};
	}
	if (vram_bytes != 0 && vram_bytes > 8ull * 1024ull * 1024ull * 1024ull) {
		return {2560, 1440};
	}
	return {1920, 1080};
}

// Best-effort VRAM estimate from a GPU marketing name, for the launcher where
// Qt's Vulkan enumeration does not expose the memory budget. Returns 0 when
// the name is not recognised; callers then fall back to the safe 1080p size.
// The emulator core logs the real Vulkan budget at startup.
[[nodiscard]] inline uint64_t EstimateVramBytes(const std::string& gpu_name) {
	const auto has = [&gpu_name](const char* needle) {
		return gpu_name.find(needle) != std::string::npos;
	};
	constexpr uint64_t kGb = 1024ull * 1024ull * 1024ull;
	if (has("2080") || has("2070")) {
		return 8 * kGb;
	}
	if (has("2060") || has("1660")) {
		return 6 * kGb;
	}
	if (has("3090") || has("7900") || has("5090")) {
		return 24 * kGb;
	}
	if (has("3080") || has("4080") || has("5080") || has("7800") || has("6800") ||
	    has("6900")) {
		return 16 * kGb;
	}
	if (has("3070") || has("7600") || has("6600")) {
		return 8 * kGb;
	}
	if (has("3060") || has("4070") || has("5070") || has("7700") || has("6700")) {
		return 12 * kGb;
	}
	return 0;
}

// UFC 5 (PPSA03540 US / PPSA03541 EU) and UFC 6 (PPSA23566). Both are PS5 Pro
// enhanced: UFC 5 raises gameplay to 4K with 60 fps KO replays, UFC 6 uses
// PSSR (about 1600p -> 4K) plus ray-traced ambient occlusion at 60 fps.
// Accepts the title ID with or without the dash, in any case.
[[nodiscard]] inline bool IsUfcTitleId(const std::string& title_id) {
	std::string normalized;
	normalized.reserve(title_id.size());
	for (const char c: title_id) {
		if (c == '-' || c == ' ') {
			continue;
		}
		normalized += static_cast<char>((c >= 'a' && c <= 'z') ? c - 'a' + 'A' : c);
	}
	return normalized == "PPSA03540" || normalized == "PPSA03541" ||
	       normalized == "PPSA23566";
}

// CPU part of the detection (name + vendor + logical cores). GPU fields are
// left for the caller: the launcher fills them from its Vulkan enumeration,
// the emulator core from the created GraphicContext.
[[nodiscard]] HardwareInfo DetectCpuHardware();

// Apply the optimized profile to emulator options. Preserves folders, user
// identity, audio and controller settings.
void ApplyOptimizedProfile(Config::ConfigOptions& cfg, const HardwareInfo& hardware);

} // namespace Hardware

#endif /* KYTY_COMMON_HARDWARE_PROFILE_H_ */
