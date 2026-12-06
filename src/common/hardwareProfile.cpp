#include "common/hardwareProfile.h"

#include "common/systemInfo.h"

#include <algorithm>
#include <thread>

namespace Hardware {

HardwareInfo DetectCpuHardware() {
	HardwareInfo info;
	info.cpu_name          = Common::GetSystemInfo().ProcessorName;
	info.cpu_logical_cores = std::max(1u, std::thread::hardware_concurrency());
	const auto& name       = info.cpu_name;
	info.cpu_is_amd        = name.find("AMD") != std::string::npos ||
	                         name.find("Ryzen") != std::string::npos;
	info.cpu_is_intel      = !info.cpu_is_amd &&
	                         (name.find("Intel") != std::string::npos ||
	                          name.find("Core i") != std::string::npos ||
	                          name.find("Xeon") != std::string::npos);
	return info;
}

void ApplyOptimizedProfile(Config::ConfigOptions& cfg, const HardwareInfo& hardware) {
	// Output: cap by VRAM. On the RTX 2080 Super (8 GB) this is 1920x1080;
	// the game still renders its Pro path and DLSS reconstructs to the
	// window size without a wasted 4K intermediate.
	const auto [width, height] = RecommendedResolution(hardware.gpu_vram_bytes);
	cfg.screen_width           = width;
	cfg.screen_height          = height;

	// 60 fps sports title: Mailbox gives vsync without FIFO latency, and the
	// virtual vblank matches the game's 60 Hz target.
	cfg.present_mode     = Config::PresentMode::Mailbox;
	cfg.vblank_frequency = 60;

	// Games whose param.json does not set ATTRIBUTE3 bit 2 (UFC 5 is one) pin a
	// 4K render even on FHD windows. Reporting an FHD output lets them take the
	// lighter path; the window size itself stays as configured above.
	cfg.video_out_fhd_enabled = true;

	// PS5 Pro mode unlocks the PSSR path in Pro-enhanced games (UFC 5/6).
	// It is a no-op for games without Trinity support in param.json.
	cfg.pro_enabled = true;
	if (IsNvidiaVendor(hardware.gpu_vendor_id) ||
	    hardware.gpu_class == GpuClass::Turing || hardware.gpu_class == GpuClass::Ampere ||
	    hardware.gpu_class == GpuClass::AdaLovelace || hardware.gpu_class == GpuClass::Blackwell) {
		cfg.pssr_upscaler = Config::PssrUpscaler::DLSS;
	} else if (hardware.gpu_class == GpuClass::Rdna) {
		cfg.pssr_upscaler = Config::PssrUpscaler::FSR;
	} else {
		cfg.pssr_upscaler = Config::PssrUpscaler::Linear;
	}
	// Turing/Ampere: preset K. Ada/Blackwell: model default (0).
	cfg.dlss_preset = RecommendedDlssPreset(hardware.gpu_class);

	// GPU work: relaxed float math and the per-game shader cache are the two
	// cheapest wins on Turing. Tessellation, occlusion queries and native RT
	// stay off: UFC's ray-traced AO does not need Vulkan ray queries, and
	// each of them costs frame time on an 8 GB card.
	cfg.relaxed_shader_float     = true;
	cfg.shader_cache_enabled     = true;
	cfg.tessellation_enabled     = false;
	cfg.occlusion_queries_enabled = false;
	cfg.native_rt                = false;

	// The PS5 CPU is AMD Zen 2. On an Intel host (i7-9700F) the loader must
	// patch AMD-only guest instructions; on an AMD host it must not.
	cfg.amd_cpu_enabled = hardware.cpu_is_intel;
	// Guest TSC stays off: it rewrites every RDTSC and only helps games that
	// run too fast. Enable it per game if timing looks wrong.
	cfg.guest_tsc_enabled = false;

	cfg.fullscreen_enabled = true;
	cfg.perf_overlay_enabled = false;
	cfg.vulkan_validation_enabled = false;
	cfg.shader_validation_enabled = false;
}

} // namespace Hardware
