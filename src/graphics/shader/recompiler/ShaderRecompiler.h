#ifndef EMULATOR_INCLUDE_EMULATOR_GRAPHICS_SHADER_RECOMPILER_SHADERRECOMPILER_H_
#define EMULATOR_INCLUDE_EMULATOR_GRAPHICS_SHADER_RECOMPILER_SHADERRECOMPILER_H_

#include "common/common.h"
#include "common/stringUtils.h"
#include "graphics/shader/recompiler/backend/spirv/SpirvEmitter.h"
#include "graphics/shader/recompiler/ir/passes/ResourceMaterialization.h"
#include "graphics/shader/recompiler/frontend/decode/ShaderDecoder.h"
#include "graphics/shader/shader.h"

#include <array>
#include <bitset>
#include <optional>
#include <span>
#include <vector>

namespace Libs::Graphics::ShaderRecompiler {

struct CompileOptions {
	ShaderType                  stage           = ShaderType::Compute;
	uint32_t                    wave_size       = 64;
	uint32_t                    user_data_base  = 0;
	uint64_t                    shader_hash     = 0;
	bool                        dump_ir                    = true;
	bool                        emit_debug_info            = false;
	const Spirv::Profile*       profile                    = &Spirv::DefaultProfile;
	std::span<const uint32_t>   user_data;
	std::span<const uint32_t>   back_code;
	ShaderStageInputInfo        input_info;
};

struct TranslateResult {
	IR::Program program;
	std::string decoded_dump;
	std::string cfg_dump;
};

struct CompileResult {
	std::vector<uint32_t>  spirv;
	std::string            decoded_dump;
	std::string            ir_dump;
	IR::Program            program;
};

// Cold-path fail-closed diagnostics only; never touched by memory-fault or dispatch hot paths.
struct CallRejectInfo {
	const char* reason = nullptr; // Static string literal.
	uint32_t call_pc = UINT32_MAX;
	uint64_t address = 0; // V# base, failing guest read address, or leaf address.
	uint64_t size = 0;    // V# byte size, failing read bytes, or leaf pc / branch target.
	uint32_t stride = 0;  // Table stride / V# stride, or linked caller offset.
	uint32_t count = 0;   // Record / unique target count, descriptor word index, or leaf bytes.
	uint32_t detail = 0;  // Table first-slot offset, leaf opcode, or clobbered SGPR index.
	std::array<uint32_t, 4> words {}; // Walked V# dwords or failing leaf instruction words.
};

// Decoded source and typed scalar call queries are retained once per cache source.
struct ShaderSource {
	struct TableCall {
		struct Candidate {
			uint32_t low  = 0;
			uint32_t high = 0;
			bool operator==(const Candidate&) const = default;
		};
		// SRT-walkable V# of a bounded table whose GPU-loaded pair already sits in the call's SGPRs.
		std::array<IR::Value, 4> descriptor;
		uint32_t              stride     = 0;
		uint32_t              offset     = 0;
		uint32_t              immediate  = 0;
		std::vector<Candidate> candidates;
	};
	struct Call {
		uint32_t instruction = 0;
		std::array<IR::Value, 2> target;
		std::bitset<128> preserved_registers;
		uint64_t address = 0;
		std::optional<TableCall> table;
	};
	struct Linked {
		struct Function {
			uint32_t site    = 0;
			uint64_t address = 0;
			uint32_t offset  = 0;
			uint32_t size    = 0;
		};
		std::vector<uint32_t> code;
		Decoder::Program decoded;
		std::vector<Function> functions;
		std::vector<std::vector<TableCall::Candidate>> candidates;
		std::vector<uint32_t> observed_function;
		// First appended word (cold-tail zero padding is replaced, trailing data is preserved).
		uint32_t caller_words = 0;
	};
	std::vector<uint32_t> code;
	Decoder::Program decoded;
	IR::ResourcePlan call_targets;
	std::vector<Call> calls;
	uint32_t unsupported_call_pc = UINT32_MAX;
	std::optional<CallRejectInfo> call_reject;
	uint32_t wave_size = 64;
	std::optional<Linked> linked;
	uint64_t revision = 0;
	std::vector<std::pair<uint64_t, uint64_t>> reads;
};

[[nodiscard]] const char* StageName(ShaderType stage);
[[nodiscard]] ShaderSource PrepareShaderSource(std::span<const uint32_t> code,
	                                           const CompileOptions& options);
// Links uniform targets fatally on invalid code; a GPU-selected table call that exceeds bounds
// or has an unreadable table/leaf sets unsupported_call_pc + call_reject, clears linked, and
// returns decoded.
const Decoder::Program& RefreshShaderSource(ShaderSource& source, const IR::SrtRuntime& runtime);
[[nodiscard]] TranslateResult TranslateProgram(const Decoder::Program& decoded,
	                                           const CompileOptions& options);

[[nodiscard]] TranslateResult TranslateProgram(std::span<const uint32_t> code,
                                               const CompileOptions& options);
[[nodiscard]] CompileResult CompileProgram(TranslateResult translated,
                                           const CompileOptions& options,
                                           const IR::ResourceSpecialization& specialization,
	                                       IR::PushData::Window push_data = {});

} // namespace Libs::Graphics::ShaderRecompiler

#endif /* EMULATOR_INCLUDE_EMULATOR_GRAPHICS_SHADER_RECOMPILER_SHADERRECOMPILER_H_ */
