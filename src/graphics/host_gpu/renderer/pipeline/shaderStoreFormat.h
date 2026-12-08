#ifndef EMULATOR_SRC_GRAPHICS_HOST_GPU_RENDERER_PIPELINE_SHADERSTOREFORMAT_H_
#define EMULATOR_SRC_GRAPHICS_HOST_GPU_RENDERER_PIPELINE_SHADERSTOREFORMAT_H_

#include "graphics/shader/recompiler/backend/spirv/SpirvEmitter.h"
#include "graphics/shader/recompiler/ir/Serialize.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <fmt/format.h>
#include <span>
#include <string>
#include <type_traits>
#include <vector>
#include <xxhash.h>

// On-disk shader store header and semantic compatibility checks. Deliberately independent of
// Vulkan, zstd and /proc/self/exe: relinking the emulator must not throw away valid SPIR-V.
namespace Libs::Graphics {

inline constexpr uint32_t kShaderStoreMagic = 0x3153534bu; // "KSS1" in little-endian bytes.
// 1: (exe mtime uint64, Spirv::Profile, maxComputeSharedMemorySize), no magic or revision.
// 2: KSS1 prefix, explicit translator revision and hashed canonical Spirv::Profile bytes.
inline constexpr uint32_t kShaderStoreSchema = 2u;
// Bump whenever IR->SPIR-V lowering, module-id inputs or record semantics change without a
// corresponding Spirv::Profile field change:
//   1: initial revisioned format (covers --lds-wait-barrier store-completion emission);
//   2: EmitBarrier promotes S_BARRIER to AcquireRelease when has_address_writes is set.
//   3: bounded V# table SWAPPC lowering and LdsWaitBarrier-transparent ray-query matching.
inline constexpr uint32_t kShaderStoreTranslatorRevision = 3u;

struct ShaderStoreHeaderInputs {
	ShaderRecompiler::Spirv::Profile profile {};
	uint32_t                         max_compute_shared_memory = 0;
	uint32_t                         translator_revision       = kShaderStoreTranslatorRevision;
	uint32_t                         schema                    = kShaderStoreSchema;
};

enum class ShaderStoreHeaderStatus : uint8_t {
	Match,
	Missing,
	ShortHeader,
	ForeignMagic,
	Schema,
	TranslatorRevision,
	SharedMemoryLimit,
	Profile,
};

struct ShaderStoreHeaderCheck {
	ShaderStoreHeaderStatus  status      = ShaderStoreHeaderStatus::Missing;
	size_t                   header_size = 0; // Valid when the header itself decoded.
	std::vector<std::string> differences;

	[[nodiscard]] bool Reusable() const { return status == ShaderStoreHeaderStatus::Match; }

	[[nodiscard]] std::string Summary() const {
		std::string out;
		for (const auto& item: differences) {
			if (!out.empty()) out += ", ";
			out += item;
		}
		return out.empty() ? std::string(status == ShaderStoreHeaderStatus::Match ? "match"
		                                                                          : "incompatible")
		                   : out;
	}
};

[[nodiscard]] inline std::vector<uint8_t>
EncodeSpirvProfile(const ShaderRecompiler::Spirv::Profile& profile) {
	ShaderRecompiler::IR::Writer writer;
	auto                         copy = profile;
	Io(writer, copy);
	return std::move(writer.bytes);
}

[[nodiscard]] inline bool DecodeSpirvProfile(std::span<const uint8_t>           bytes,
                                             ShaderRecompiler::Spirv::Profile& profile) {
	ShaderRecompiler::IR::Reader reader {.bytes = bytes, .insts = {}, .ok = true};
	Io(reader, profile);
	return reader.ok && reader.bytes.empty();
}

template <typename T> [[nodiscard]] inline auto StoreScalarText(const T& value) {
	if constexpr (std::is_same_v<T, bool>) {
		return static_cast<unsigned>(value);
	} else if constexpr (std::is_enum_v<T>) {
		return static_cast<std::underlying_type_t<T>>(value);
	} else {
		return value;
	}
}

// Compares stored canonical profile bytes against `expected`, naming each differing field.
[[nodiscard]] inline std::vector<std::string>
DiffSpirvProfiles(std::span<const uint8_t>                 stored_bytes,
                  const ShaderRecompiler::Spirv::Profile& expected) {
	const auto expected_bytes = EncodeSpirvProfile(expected);
	if (std::ranges::equal(stored_bytes, expected_bytes)) {
		return {};
	}
	ShaderRecompiler::Spirv::Profile stored {};
	if (!DecodeSpirvProfile(stored_bytes, stored)) {
		return {fmt::format("profile.encoding(bytes={}->{} hash={:016x}->{:016x})",
		                    stored_bytes.size(), expected_bytes.size(),
		                    stored_bytes.empty()
		                        ? 0ull
		                        : XXH3_64bits(stored_bytes.data(), stored_bytes.size()),
		                    XXH3_64bits(expected_bytes.data(), expected_bytes.size()))};
	}
	std::vector<std::string> out;
	const auto field = [&out]<typename T>(const char* name, const T& a, const T& b) {
		if (a != b) {
			out.push_back(fmt::format("profile.{}={}->{}", name, StoreScalarText(a),
			                          StoreScalarText(b)));
		}
	};
	field("maintenance8", stored.maintenance8, expected.maintenance8);
	field("native_float_min_max", stored.native_float_min_max, expected.native_float_min_max);
	field("device_clock_period_ps", stored.device_clock_period_ps, expected.device_clock_period_ps);
	field("robust_buffer_access", stored.robust_buffer_access, expected.robust_buffer_access);
	field("r8_srgb_views", stored.r8_srgb_views, expected.r8_srgb_views);
	field("r8g8_srgb_views", stored.r8g8_srgb_views, expected.r8g8_srgb_views);
	field("relaxed_float", stored.relaxed_float, expected.relaxed_float);
	field("ray_query", stored.ray_query, expected.ray_query);
	field("lds_wait_barrier", stored.lds_wait_barrier, expected.lds_wait_barrier);
	if (out.empty()) {
		out.push_back("profile.noncanonical-encoding");
	}
	return out;
}

[[nodiscard]] inline std::vector<uint8_t>
EncodeShaderStoreHeader(const ShaderStoreHeaderInputs& inputs) {
	ShaderRecompiler::IR::Writer writer;
	const auto                   magic         = kShaderStoreMagic;
	const auto                   profile_bytes = EncodeSpirvProfile(inputs.profile);
	const auto                   profile_hash =
	    XXH3_64bits(profile_bytes.data(), profile_bytes.size());
	auto copy = profile_bytes;
	ShaderRecompiler::IR::IoAll(writer, magic, inputs.schema, inputs.translator_revision,
	                            inputs.max_compute_shared_memory, profile_hash, copy);
	return std::move(writer.bytes);
}

[[nodiscard]] inline ShaderStoreHeaderCheck
CheckShaderStoreHeader(std::span<const uint8_t> bytes, const ShaderStoreHeaderInputs& expected) {
	ShaderStoreHeaderCheck check;
	if (bytes.empty()) {
		check.differences.emplace_back("empty-store");
		return check;
	}
	constexpr size_t kPrefixSize = 4u * sizeof(uint32_t) + sizeof(uint64_t) + sizeof(uint32_t);
	if (bytes.size() < sizeof(uint32_t)) {
		check.status = ShaderStoreHeaderStatus::ShortHeader;
		check.differences.push_back(fmt::format("short-header({}B)", bytes.size()));
		return check;
	}
	uint32_t magic = 0;
	std::memcpy(&magic, bytes.data(), sizeof(magic));
	if (magic != kShaderStoreMagic) {
		check.status = ShaderStoreHeaderStatus::ForeignMagic;
		check.differences.push_back(
		    fmt::format("magic=0x{:08x}->0x{:08x} (foreign or legacy exe-mtime store)", magic,
		                kShaderStoreMagic));
		return check;
	}
	if (bytes.size() < kPrefixSize) {
		check.status = ShaderStoreHeaderStatus::ShortHeader;
		check.differences.push_back(fmt::format("short-header({}B<{}B)", bytes.size(), kPrefixSize));
		return check;
	}
	ShaderRecompiler::IR::Reader reader {.bytes = bytes, .insts = {}, .ok = true};
	uint32_t                     schema             = 0;
	uint32_t                     revision           = 0;
	uint32_t                     shared_memory      = 0;
	uint64_t                     stored_hash        = 0;
	std::vector<uint8_t>         stored_profile;
	ShaderRecompiler::IR::IoAll(reader, magic, schema, revision, shared_memory, stored_hash,
	                            stored_profile);
	if (!reader.ok) {
		check.status = ShaderStoreHeaderStatus::ShortHeader;
		check.differences.push_back(fmt::format("short-header-profile({}B)", bytes.size()));
		return check;
	}
	check.header_size = bytes.size() - reader.bytes.size();

	if (schema != expected.schema) {
		check.status = ShaderStoreHeaderStatus::Schema;
		check.differences.push_back(fmt::format("schema={}->{}", schema, expected.schema));
	}
	if (revision != expected.translator_revision) {
		if (check.differences.empty()) check.status = ShaderStoreHeaderStatus::TranslatorRevision;
		check.differences.push_back(fmt::format("translator_revision={}->{}", revision,
		                                        expected.translator_revision));
	}
	if (shared_memory != expected.max_compute_shared_memory) {
		if (check.differences.empty()) check.status = ShaderStoreHeaderStatus::SharedMemoryLimit;
		check.differences.push_back(fmt::format("max_compute_shared_memory={}->{}", shared_memory,
		                                        expected.max_compute_shared_memory));
	}
	const auto expected_profile = EncodeSpirvProfile(expected.profile);
	const auto expected_hash = XXH3_64bits(expected_profile.data(), expected_profile.size());
	if (stored_profile != expected_profile || stored_hash != expected_hash) {
		if (check.differences.empty()) check.status = ShaderStoreHeaderStatus::Profile;
		auto profile_diff = DiffSpirvProfiles(stored_profile, expected.profile);
		check.differences.insert(check.differences.end(), profile_diff.begin(), profile_diff.end());
		if (stored_profile == expected_profile && stored_hash != expected_hash) {
			check.differences.push_back(
			    fmt::format("profile.hash={:016x}->{:016x}", stored_hash, expected_hash));
		}
	}
	if (check.differences.empty()) check.status = ShaderStoreHeaderStatus::Match;
	return check;
}

} // namespace Libs::Graphics

#endif // EMULATOR_SRC_GRAPHICS_HOST_GPU_RENDERER_PIPELINE_SHADERSTOREFORMAT_H_
