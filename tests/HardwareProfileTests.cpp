#include "common/emulatorConfig.h"
#include "common/hardwareProfile.h"

#include <gtest/gtest.h>

#include <filesystem>

namespace {

TEST(HardwareProfile, ClassifyGpusByNameAndDeviceId) {
	EXPECT_EQ(Hardware::ClassifyGpu(0x10deu, 0x1e82u,
	                                "NVIDIA GeForce RTX 2080 SUPER"),
	          Hardware::GpuClass::Turing);
	EXPECT_EQ(Hardware::ClassifyGpu(0x10deu, 0x1f02u,
	                                "NVIDIA GeForce RTX 2070 SUPER"),
	          Hardware::GpuClass::Turing);
	EXPECT_EQ(Hardware::ClassifyGpu(0x10deu, 0x2206u,
	                                "NVIDIA GeForce RTX 3080"),
	          Hardware::GpuClass::Ampere);
	EXPECT_EQ(Hardware::ClassifyGpu(0x10deu, 0x2684u,
	                                "NVIDIA GeForce RTX 4090"),
	          Hardware::GpuClass::AdaLovelace);
	EXPECT_EQ(Hardware::ClassifyGpu(0x1002u, 0x744cu,
	                                "AMD Radeon RX 7700 XT"),
	          Hardware::GpuClass::Rdna);
}

TEST(HardwareProfile, TuringAndAmpereUseFirstGenerationPreset) {
	EXPECT_EQ(Hardware::RecommendedDlssPreset(Hardware::GpuClass::Turing),
	          Hardware::DLSS_PRESET_K);
	EXPECT_EQ(Hardware::RecommendedDlssPreset(Hardware::GpuClass::Ampere),
	          Hardware::DLSS_PRESET_K);
	EXPECT_EQ(Hardware::RecommendedDlssPreset(Hardware::GpuClass::AdaLovelace), 0u);
	EXPECT_EQ(Hardware::RecommendedDlssPreset(Hardware::GpuClass::Blackwell), 0u);
	EXPECT_EQ(Hardware::EffectiveDlssPreset(4, Hardware::GpuClass::Turing), 4u);
	EXPECT_EQ(Hardware::EffectiveDlssPreset(0, Hardware::GpuClass::Turing),
	          Hardware::DLSS_PRESET_K);
}

TEST(HardwareProfile, ResolutionStaysWithinVramBudget) {
	const std::pair<uint32_t, uint32_t> res_1080p {1920, 1080};
	const std::pair<uint32_t, uint32_t> res_1440p {2560, 1440};
	EXPECT_EQ(Hardware::RecommendedResolution(8ull * 1024 * 1024 * 1024), res_1080p);
	EXPECT_EQ(Hardware::RecommendedResolution(12ull * 1024 * 1024 * 1024), res_1440p);
	EXPECT_EQ(Hardware::RecommendedResolution(0), res_1080p);
}

TEST(HardwareProfile, UfcTitlesAreRecognized) {
	EXPECT_TRUE(Hardware::IsUfcTitleId("PPSA03540"));
	EXPECT_TRUE(Hardware::IsUfcTitleId("ppsa03541"));
	EXPECT_TRUE(Hardware::IsUfcTitleId("PPSA-23566"));
	EXPECT_TRUE(Hardware::IsUfcTitleId("ppsa-23566"));
	EXPECT_FALSE(Hardware::IsUfcTitleId("PPSA00000"));
	EXPECT_FALSE(Hardware::IsUfcTitleId("CUSA00000"));
}

TEST(HardwareProfile, OptimizedProfileKeepsUserDataAndAppliesTargetDefaults) {
	Config::ConfigOptions cfg;
	cfg.user_name    = "Player";
	cfg.dlss_folder  = std::filesystem::path("models");
	cfg.fsr_folder   = std::filesystem::path("fsr");
	cfg.fullscreen_enabled = false;
	cfg.native_rt    = true;
	cfg.flush_draws  = 123;
	Hardware::HardwareInfo hardware;
	hardware.cpu_name          = "Intel(R) Core(TM) i7-9700F CPU @ 3.00GHz";
	hardware.cpu_logical_cores = 8;
	hardware.cpu_is_intel      = true;
	hardware.gpu_name          = "NVIDIA GeForce RTX 2080 SUPER";
	hardware.gpu_vendor_id     = 0x10de;
	hardware.gpu_device_id     = 0x1e82;
	hardware.gpu_vram_bytes    = 8ull * 1024 * 1024 * 1024;
	hardware.gpu_class         = Hardware::GpuClass::Turing;
	hardware.system_ram_bytes  = 64ull * 1024 * 1024 * 1024;
	Hardware::ApplyOptimizedProfile(cfg, hardware);
	EXPECT_EQ(cfg.user_name, "Player");
	EXPECT_EQ(cfg.dlss_folder, std::filesystem::path("models"));
	EXPECT_EQ(cfg.fsr_folder, std::filesystem::path("fsr"));
	EXPECT_EQ(cfg.flush_draws, 123);
	EXPECT_EQ(cfg.screen_width, 1920u);
	EXPECT_EQ(cfg.video_out_fhd_enabled, true);
	EXPECT_EQ(cfg.screen_height, 1080u);
	EXPECT_EQ(cfg.present_mode, Config::PresentMode::Mailbox);
	EXPECT_EQ(cfg.vblank_frequency, 60u);
	EXPECT_TRUE(cfg.pro_enabled);
	EXPECT_EQ(cfg.pssr_upscaler, Config::PssrUpscaler::DLSS);
	EXPECT_EQ(cfg.dlss_preset, Hardware::DLSS_PRESET_K);
	EXPECT_TRUE(cfg.relaxed_shader_float);
	EXPECT_TRUE(cfg.shader_cache_enabled);
	EXPECT_FALSE(cfg.tessellation_enabled);
	EXPECT_FALSE(cfg.occlusion_queries_enabled);
	EXPECT_FALSE(cfg.native_rt);
	EXPECT_TRUE(cfg.amd_cpu_enabled);
	EXPECT_FALSE(cfg.guest_tsc_enabled);
	EXPECT_TRUE(cfg.fullscreen_enabled);
}

} // namespace

int main(int argc, char** argv) {
	testing::InitGoogleTest(&argc, argv);
	return RUN_ALL_TESTS();
}
