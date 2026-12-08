#include "common/emulatorConfig.h"
#include "graphics/host_gpu/renderer/pipeline/shaderStoreFormat.h"
#include "graphics/host_gpu/renderer/pipeline/shaderVariantDiff.h"
#include "graphics/shader/recompiler/ir/Serialize.h"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

namespace {

using Libs::Graphics::CheckShaderStoreHeader;
using Libs::Graphics::ComputeVariantPrior;
using Libs::Graphics::DescribeNewComputeVariant;
using Libs::Graphics::DiffSpecializations;
using Libs::Graphics::DiffSpirvProfiles;
using Libs::Graphics::EncodeShaderStoreHeader;
using Libs::Graphics::kShaderStoreSchema;
using Libs::Graphics::kShaderStoreTranslatorRevision;
using Libs::Graphics::ShaderStoreHeaderInputs;
using Libs::Graphics::ShaderStoreHeaderStatus;
using Libs::Graphics::ShaderRecompiler::Spirv::Profile;
using Libs::Graphics::ShaderRecompiler::IR::PushData;
using Libs::Graphics::ShaderRecompiler::IR::ResourceSpecialization;

bool Contains(const std::vector<std::string> &items, const std::string &needle) {
  return std::ranges::any_of(items, [&](const std::string &item) {
    return item.find(needle) != std::string::npos;
  });
}

bool Contains(const std::string &text, const std::string &needle) {
  return text.find(needle) != std::string::npos;
}

ShaderStoreHeaderInputs BaseInputs() {
  return {.profile =
              {.robust_buffer_access = true, .r8_srgb_views = true, .ray_query = true},
          .max_compute_shared_memory = 32768u};
}

bool CheckHeaderMatchAndRelinkSurvival(unsigned &tested) {
  const auto inputs = BaseInputs();
  const auto encoded = EncodeShaderStoreHeader(inputs);
  const auto check = CheckShaderStoreHeader(encoded, inputs);
  if (encoded.empty() || !check.Reusable() || check.header_size != encoded.size() ||
      !check.differences.empty()) {
    std::fprintf(stderr, "header: identical inputs did not match (%s)\n",
                 check.Summary().c_str());
    return false;
  }
  // Appended records are not part of the header check.
  auto with_record = encoded;
  with_record.insert(with_record.end(), {1, 2, 3, 4});
  const auto prefixed = CheckShaderStoreHeader(with_record, inputs);
  if (!prefixed.Reusable() || prefixed.header_size != encoded.size()) {
    std::fprintf(stderr, "header: record bytes changed header size\n");
    return false;
  }
  // A relink only changes the executable file, never these semantic inputs. Lowering changes need
  // explicit revisions: >= 2 (lds_wait_barrier + S_BARRIER) and >= 3 (table SWAPPC calls and
  // LdsWaitBarrier-transparent ray queries; every rev-2 store cached software-only BVH loops).
  if (kShaderStoreSchema < 2u || kShaderStoreTranslatorRevision < 3u) {
    std::fprintf(stderr, "header: translator revision %u / schema %u is stale\n",
                 kShaderStoreTranslatorRevision, kShaderStoreSchema);
    return false;
  }
  tested += 3u;
  return true;
}

bool CheckHeaderRejections(unsigned &tested) {
  const auto inputs = BaseInputs();
  const auto encoded = EncodeShaderStoreHeader(inputs);

  // Legacy v1 header: (exe mtime uint64, Spirv::Profile, maxComputeSharedMemorySize).
  Libs::Graphics::ShaderRecompiler::IR::Writer legacy;
  auto profile = inputs.profile;
  const uint64_t exe_mtime = 0x18d2a3b4c5d6e7f0ull;
  Libs::Graphics::ShaderRecompiler::IR::IoAll(legacy, exe_mtime, profile,
                                              inputs.max_compute_shared_memory);
  const auto legacy_check = CheckShaderStoreHeader(legacy.bytes, inputs);
  if (legacy_check.Reusable() ||
      legacy_check.status != ShaderStoreHeaderStatus::ForeignMagic) {
    std::fprintf(stderr, "header: legacy exe-mtime header was reused\n");
    return false;
  }
  ++tested;

  // CheckShaderStore flips byte 0 to model a stale store.
  for (size_t byte : {size_t{0}, size_t{1}, size_t{2}, size_t{3}}) {
    auto flipped = encoded;
    flipped[byte] ^= 0xffu;
    const auto check = CheckShaderStoreHeader(flipped, inputs);
    if (check.Reusable() || check.status != ShaderStoreHeaderStatus::ForeignMagic) {
      std::fprintf(stderr, "header: flipped magic byte %zu was accepted\n", byte);
      return false;
    }
    ++tested;
  }

  for (size_t cut : {size_t{0}, size_t{1}, size_t{4}, size_t{8}, encoded.size() - 1u}) {
    const auto short_bytes = std::span<const uint8_t>(encoded).first(cut);
    const auto check = CheckShaderStoreHeader(short_bytes, inputs);
    const auto expected_status =
        cut == 0 ? ShaderStoreHeaderStatus::Missing : ShaderStoreHeaderStatus::ShortHeader;
    if (check.Reusable() || check.status != expected_status) {
      std::fprintf(stderr, "header: truncated header of %zu bytes gave %s\n", cut,
                   check.Summary().c_str());
      return false;
    }
    ++tested;
  }

  auto old_translator = inputs;
  old_translator.translator_revision = kShaderStoreTranslatorRevision - 1u;
  const auto translator_check =
      CheckShaderStoreHeader(EncodeShaderStoreHeader(old_translator), inputs);
  if (translator_check.Reusable() ||
      translator_check.status != ShaderStoreHeaderStatus::TranslatorRevision ||
      !Contains(translator_check.differences, "translator_revision=")) {
    std::fprintf(stderr, "header: translator bump not named (%s)\n",
                 translator_check.Summary().c_str());
    return false;
  }
  ++tested;

  // Rev-2 stores predate table-call lowering and cached BVH loops rejected by LdsWaitBarrier.
  auto rev2 = inputs;
  rev2.translator_revision = 2u;
  const auto rev2_check = CheckShaderStoreHeader(EncodeShaderStoreHeader(rev2), inputs);
  if (rev2_check.Reusable() || rev2_check.status != ShaderStoreHeaderStatus::TranslatorRevision ||
      !Contains(rev2_check.differences, "translator_revision=2->")) {
    std::fprintf(stderr, "header: rev-2 store was not invalidated (%s)\n",
                 rev2_check.Summary().c_str());
    return false;
  }
  ++tested;

  auto old_schema = inputs;
  old_schema.schema = kShaderStoreSchema - 1u;
  const auto schema_check = CheckShaderStoreHeader(EncodeShaderStoreHeader(old_schema), inputs);
  if (schema_check.Reusable() || schema_check.status != ShaderStoreHeaderStatus::Schema ||
      !Contains(schema_check.differences, "schema=")) {
    std::fprintf(stderr, "header: schema bump not named\n");
    return false;
  }
  ++tested;

  auto old_limit = inputs;
  old_limit.max_compute_shared_memory = 65536u;
  const auto limit_check = CheckShaderStoreHeader(EncodeShaderStoreHeader(old_limit), inputs);
  if (limit_check.Reusable() ||
      limit_check.status != ShaderStoreHeaderStatus::SharedMemoryLimit ||
      !Contains(limit_check.differences, "max_compute_shared_memory=65536->32768")) {
    std::fprintf(stderr, "header: shared memory limit not named (%s)\n",
                 limit_check.Summary().c_str());
    return false;
  }
  ++tested;

  // Every current profile switch must invalidate the store and name its own field.
  const auto expect_profile_diff = [&](Profile changed, const char *field) {
    auto stored = inputs;
    stored.profile = changed;
    const auto check = CheckShaderStoreHeader(EncodeShaderStoreHeader(stored), inputs);
    if (check.Reusable() || check.status != ShaderStoreHeaderStatus::Profile ||
        !Contains(check.differences, field)) {
      std::fprintf(stderr, "header: %s mismatch not named (%s)\n", field,
                   check.Summary().c_str());
      return false;
    }
    ++tested;
    return true;
  };
  auto changed = inputs.profile;
  changed.maintenance8 = !changed.maintenance8;
  if (!expect_profile_diff(changed, "profile.maintenance8=")) return false;
  changed = inputs.profile;
  changed.native_float_min_max = !changed.native_float_min_max;
  if (!expect_profile_diff(changed, "profile.native_float_min_max=")) return false;
  changed = inputs.profile;
  changed.device_clock_period_ps = 1000u;
  if (!expect_profile_diff(changed, "profile.device_clock_period_ps=1000->0")) return false;
  changed = inputs.profile;
  changed.robust_buffer_access = !changed.robust_buffer_access;
  if (!expect_profile_diff(changed, "profile.robust_buffer_access=0->1")) return false;
  changed = inputs.profile;
  changed.r8_srgb_views = !changed.r8_srgb_views;
  if (!expect_profile_diff(changed, "profile.r8_srgb_views=0->1")) return false;
  changed = inputs.profile;
  changed.r8g8_srgb_views = !changed.r8g8_srgb_views;
  if (!expect_profile_diff(changed, "profile.r8g8_srgb_views=")) return false;
  changed = inputs.profile;
  changed.relaxed_float = !changed.relaxed_float;
  if (!expect_profile_diff(changed, "profile.relaxed_float=")) return false;
  changed = inputs.profile;
  changed.ray_query = !changed.ray_query;
  if (!expect_profile_diff(changed, "profile.ray_query=0->1")) return false;
  changed = inputs.profile;
  changed.lds_wait_barrier = !changed.lds_wait_barrier;
  if (!expect_profile_diff(changed, "profile.lds_wait_barrier=1->0")) return false;

  // A profile from a build with extra fields (or corrupt profile payload) is never reused.
  Libs::Graphics::ShaderRecompiler::IR::Writer extra_profile;
  Libs::Graphics::ShaderRecompiler::IR::IoAll(extra_profile, inputs.profile, uint32_t{7});
  const auto profile_diff = DiffSpirvProfiles(extra_profile.bytes, inputs.profile);
  if (profile_diff.empty() || !Contains(profile_diff, "profile.encoding")) {
    std::fprintf(stderr, "header: extended profile encoding was treated as equal\n");
    return false;
  }
  ++tested;

  // Multiple reasons are reported together so one log line explains the whole reset.
  auto multi = old_translator;
  multi.max_compute_shared_memory = 16384u;
  multi.profile.lds_wait_barrier = true;
  const auto multi_check = CheckShaderStoreHeader(EncodeShaderStoreHeader(multi), inputs);
  if (!Contains(multi_check.differences, "translator_revision=") ||
      !Contains(multi_check.differences, "max_compute_shared_memory=") ||
      !Contains(multi_check.differences, "profile.lds_wait_barrier=")) {
    std::fprintf(stderr, "header: combined reasons lost (%s)\n", multi_check.Summary().c_str());
    return false;
  }
  ++tested;
  return true;
}

bool CheckVariantDiff(unsigned &tested) {
  using Libs::Graphics::ShaderRecompiler::Decoder::ImageDimension;
  using Libs::Graphics::Prospero::BufferFormat;
  ResourceSpecialization base;
  base.buffers.resize(2);
  base.images.resize(1);
  base.samplers.resize(1);

  const std::array<ComputeVariantPrior, 0> none{};
  if (DescribeNewComputeVariant(none, base, PushData::NoStart) != "first-variant") {
    std::fprintf(stderr, "variant: cold module was not labelled first-variant\n");
    return false;
  }
  ++tested;

  if (!DiffSpecializations(base, PushData::NoStart, base, PushData::NoStart).empty()) {
    std::fprintf(stderr, "variant: identical specialization produced a diff\n");
    return false;
  }
  ++tested;

  auto stride = base;
  stride.buffers[1].packed_stride = 16;
  stride.buffers[1].zero_stride_oob = true;
  const auto stride_diff = DiffSpecializations(base, PushData::NoStart, stride, 8u);
  if (!Contains(stride_diff, "push_data=none->8") ||
      !Contains(stride_diff, "buf[1].packed_stride=0->16") ||
      !Contains(stride_diff, "buf[1].zero_stride_oob=0->1")) {
    std::fprintf(stderr, "variant: buffer/push diff incomplete\n");
    return false;
  }
  ++tested;

  auto indirect = base;
  indirect.buffers[0].indirect_root = 3u;
  indirect.buffers[0].indirect_search_iterations = 4u;
  indirect.images[0].dimension = ImageDimension::Dim2D;
  indirect.images[0].numeric_class = Libs::Graphics::Prospero::TextureNumericClass::Float;
  indirect.samplers[0].indirect_mapping_offset = 2u;
  const auto indirect_diff =
      DiffSpecializations(base, PushData::NoStart, indirect, PushData::NoStart);
  if (!Contains(indirect_diff, "buf[0].indirect_root=") ||
      !Contains(indirect_diff, "buf[0].indirect_search_iterations=0->4") ||
      !Contains(indirect_diff, "img[0].dimension=") ||
      !Contains(indirect_diff, "img[0].numeric_class=") ||
      !Contains(indirect_diff, "smp[0].indirect_mapping_offset=0->2")) {
    std::fprintf(stderr, "variant: indirect/image/sampler diff incomplete\n");
    return false;
  }
  ++tested;

  auto format = base;
  format.buffers[0].descriptor_format = BufferFormat::k32Float;
  format.buffers[0].descriptor_swizzle = 0u;
  format.buffers[0].scalar_empty = true;
  format.images[0].mip_count = 5u;
  format.images[0].cube = true;
  format.images[0].heap = true;
  const auto format_diff = DiffSpecializations(base, 4u, format, 12u);
  if (!Contains(format_diff, "push_data=4->12") ||
      !Contains(format_diff, "buf[0].descriptor_format=") ||
      !Contains(format_diff, "buf[0].descriptor_swizzle=") ||
      !Contains(format_diff, "buf[0].scalar_empty=0->1") ||
      !Contains(format_diff, "img[0].mip_count=1->5") ||
      !Contains(format_diff, "img[0].cube=0->1") ||
      !Contains(format_diff, "img[0].heap=0->1")) {
    std::fprintf(stderr, "variant: format/image diff incomplete\n");
    return false;
  }
  ++tested;

  auto counts = base;
  counts.buffers.pop_back();
  counts.images.clear();
  const auto count_diff = DiffSpecializations(base, 4u, counts, 4u);
  if (!Contains(count_diff, "buf.count=2->1") || !Contains(count_diff, "img.count=1->0")) {
    std::fprintf(stderr, "variant: resource count diff incomplete\n");
    return false;
  }
  ++tested;

  const std::array<ComputeVariantPrior, 2> priors{{
      {.push_data_start_dword = PushData::NoStart, .specialization = &base},
      {.push_data_start_dword = 8u, .specialization = &stride},
  }};
  const auto summary = DescribeNewComputeVariant(priors, indirect, PushData::NoStart);
  if (!Contains(summary, "v0:") || !Contains(summary, "v1:") ||
      !Contains(summary, "indirect_search_iterations=0->4")) {
    std::fprintf(stderr, "variant: multi-prior summary incomplete (%s)\n", summary.c_str());
    return false;
  }
  const auto call_only = DescribeNewComputeVariant(priors, base, PushData::NoStart);
  if (!Contains(call_only, "call-code")) {
    std::fprintf(stderr, "variant: layout-identical new module did not name call-code (%s)\n",
                 call_only.c_str());
    return false;
  }
  tested += 2u;
  return true;
}

bool CheckComputeBinaryDumpPolicy(unsigned &tested) {
  Config::ConfigOptions options;
  if (Config::ShouldDumpComputeShaderBinary(options)) {
    std::fprintf(stderr, "cs dump: enabled by default\n");
    return false;
  }
  options.compute_shader_dump_enabled = true;
  options.shader_log_direction = Config::LogDirection::Silent;
  if (!Config::ShouldDumpComputeShaderBinary(options) ||
      Config::ShouldDumpGraphicsDebugArtifacts(options)) {
    std::fprintf(stderr, "cs dump: --dump-compute-shaders leaked into full debug dump\n");
    return false;
  }
  options.compute_shader_dump_enabled = false;
  options.graphics_debug_dump_enabled = true;
  if (!Config::ShouldDumpComputeShaderBinary(options) ||
      !Config::ShouldDumpGraphicsDebugArtifacts(options)) {
    std::fprintf(stderr, "cs dump: --graphics-debug-dump no longer dumps CS binaries\n");
    return false;
  }
  tested += 3u;
  return true;
}

} // namespace

int main() {
  unsigned tested = 0;
  if (!CheckHeaderMatchAndRelinkSurvival(tested) || !CheckHeaderRejections(tested) ||
      !CheckVariantDiff(tested) || !CheckComputeBinaryDumpPolicy(tested)) {
    return 1;
  }
  std::printf("ShaderStoreFormatTests: %u cases passed\n", tested);
  return 0;
}
