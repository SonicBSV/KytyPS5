#ifndef EMULATOR_SRC_GRAPHICS_HOST_GPU_RENDERER_PIPELINE_SHADERVARIANTDIFF_H_
#define EMULATOR_SRC_GRAPHICS_HOST_GPU_RENDERER_PIPELINE_SHADERVARIANTDIFF_H_

#include "graphics/host_gpu/renderer/pipeline/shaderStoreFormat.h"
#include "graphics/shader/recompiler/ir/passes/ResourceMaterialization.h"

#include <algorithm>
#include <cstdint>
#include <fmt/format.h>
#include <span>
#include <string>
#include <vector>

// Human-readable explanation of why one guest shader hash compiled another module id. Used for
// CS recompiles so a multi-id shader points at the exact descriptor/specialization fields.
namespace Libs::Graphics {

struct ComputeVariantPrior {
	uint32_t                                      push_data_start_dword =
	    ShaderRecompiler::IR::PushData::NoStart;
	const ShaderRecompiler::IR::ResourceSpecialization* specialization = nullptr;
};

[[nodiscard]] inline std::string FormatPushStart(uint32_t start) {
	return start == ShaderRecompiler::IR::PushData::NoStart ? std::string("none")
	                                                        : fmt::format("{}", start);
}

[[nodiscard]] inline std::vector<std::string>
DiffSpecializations(const ShaderRecompiler::IR::ResourceSpecialization& before,
                    uint32_t                                            before_push,
                    const ShaderRecompiler::IR::ResourceSpecialization& after,
                    uint32_t                                            after_push) {
	std::vector<std::string> out;
	if (before_push != after_push) {
		out.push_back(fmt::format("push_data={}->{}", FormatPushStart(before_push),
		                          FormatPushStart(after_push)));
	}
	const auto field = [&out]<typename T>(const std::string& prefix, const char* name, const T& a,
	                                      const T& b) {
		if (a != b) {
			out.push_back(fmt::format("{}{}={}->{}", prefix, name, StoreScalarText(a),
			                          StoreScalarText(b)));
		}
	};
	const auto count = [&out](const char* kind, size_t a, size_t b) {
		if (a != b) out.push_back(fmt::format("{}.count={}->{}", kind, a, b));
	};

	count("buf", before.buffers.size(), after.buffers.size());
	for (size_t i = 0; i < std::min(before.buffers.size(), after.buffers.size()); ++i) {
		const auto& a      = before.buffers[i];
		const auto& b      = after.buffers[i];
		const auto  prefix = fmt::format("buf[{}].", i);
		field(prefix, "packed_stride", a.packed_stride, b.packed_stride);
		field(prefix, "descriptor_format", a.descriptor_format, b.descriptor_format);
		field(prefix, "descriptor_swizzle", a.descriptor_swizzle, b.descriptor_swizzle);
		field(prefix, "zero_stride_oob", a.zero_stride_oob, b.zero_stride_oob);
		field(prefix, "scalar_empty", a.scalar_empty, b.scalar_empty);
		field(prefix, "indirect_root", a.indirect_root, b.indirect_root);
		field(prefix, "indirect_mapping_offset", a.indirect_mapping_offset,
		      b.indirect_mapping_offset);
		field(prefix, "indirect_search_iterations", a.indirect_search_iterations,
		      b.indirect_search_iterations);
	}

	count("img", before.images.size(), after.images.size());
	for (size_t i = 0; i < std::min(before.images.size(), after.images.size()); ++i) {
		const auto& a      = before.images[i];
		const auto& b      = after.images[i];
		const auto  prefix = fmt::format("img[{}].", i);
		field(prefix, "numeric_class", a.numeric_class, b.numeric_class);
		field(prefix, "dimension", a.dimension, b.dimension);
		field(prefix, "mip_count", a.mip_count, b.mip_count);
		field(prefix, "conversion_format", a.conversion_format, b.conversion_format);
		field(prefix, "shader_swizzle", a.shader_swizzle, b.shader_swizzle);
		field(prefix, "srgb_decode", a.srgb_decode, b.srgb_decode);
		field(prefix, "indirect_root", a.indirect_root, b.indirect_root);
		field(prefix, "indirect_mapping_offset", a.indirect_mapping_offset,
		      b.indirect_mapping_offset);
		field(prefix, "indirect_search_iterations", a.indirect_search_iterations,
		      b.indirect_search_iterations);
		field(prefix, "cube", a.cube, b.cube);
		field(prefix, "skip_degamma", a.skip_degamma, b.skip_degamma);
		field(prefix, "fmask", a.fmask, b.fmask);
		field(prefix, "heap", a.heap, b.heap);
	}

	count("smp", before.samplers.size(), after.samplers.size());
	for (size_t i = 0; i < std::min(before.samplers.size(), after.samplers.size()); ++i) {
		const auto& a      = before.samplers[i];
		const auto& b      = after.samplers[i];
		const auto  prefix = fmt::format("smp[{}].", i);
		field(prefix, "indirect_root", a.indirect_root, b.indirect_root);
		field(prefix, "indirect_mapping_offset", a.indirect_mapping_offset,
		      b.indirect_mapping_offset);
		field(prefix, "indirect_search_iterations", a.indirect_search_iterations,
		      b.indirect_search_iterations);
	}
	return out;
}

[[nodiscard]] inline std::string
DescribeNewComputeVariant(std::span<const ComputeVariantPrior>             priors,
                          const ShaderRecompiler::IR::ResourceSpecialization& current,
                          uint32_t                                            current_push) {
	if (priors.empty()) {
		return "first-variant";
	}
	std::string out;
	bool        layout_match = false;
	size_t      shown        = 0;
	for (size_t i = 0; i < priors.size() && shown < 3u; ++i) {
		const auto* spec = priors[i].specialization;
		if (spec == nullptr) continue;
		auto diff = DiffSpecializations(*spec, priors[i].push_data_start_dword, current,
		                                current_push);
		if (diff.empty()) {
			layout_match = true;
			continue;
		}
		if (!out.empty()) out += "; ";
		out += fmt::format("v{}:", i);
		constexpr size_t kMaxItems = 6;
		for (size_t j = 0; j < std::min(diff.size(), kMaxItems); ++j) {
			if (j != 0) out += ' ';
			out += diff[j];
		}
		if (diff.size() > kMaxItems) out += fmt::format(" (+{} more)", diff.size() - kMaxItems);
		++shown;
	}
	if (layout_match) {
		if (!out.empty()) out += "; ";
		out += "layout-match(call-code)";
	}
	if (priors.size() > 3u) {
		out += fmt::format(" (+{} older variants)", priors.size() - 3u);
	}
	return out;
}

} // namespace Libs::Graphics

#endif // EMULATOR_SRC_GRAPHICS_HOST_GPU_RENDERER_PIPELINE_SHADERVARIANTDIFF_H_
