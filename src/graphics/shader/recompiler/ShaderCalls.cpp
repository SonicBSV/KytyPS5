#include "graphics/shader/recompiler/ShaderCalls.h"

#include "common/assert.h"
#include "graphics/shader/recompiler/ShaderRecompiler.h"
#include "graphics/shader/recompiler/frontend/cfg/ShaderCFG.h"
#include "graphics/shader/recompiler/frontend/decode/ShaderDecoder.h"
#include "graphics/shader/recompiler/frontend/translate/Translator.h"
#include "graphics/shader/recompiler/ir/ShaderIR.h"
#include "graphics/shader/recompiler/ir/passes/ConstantPropagation.h"
#include "graphics/shader/recompiler/ir/passes/DeadCodeElimination.h"
#include "graphics/shader/recompiler/ir/passes/SrtWalker.h"
#include "graphics/shader/recompiler/ir/passes/SsaRewrite.h"
#include "graphics/shader/shaderBindings.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cstring>
#include <functional>
#include <map>
#include <memory>
#include <set>
#include <span>
#include <utility>
#include <vector>

namespace Libs::Graphics::ShaderRecompiler {

namespace {

using TableCall      = ShaderSource::TableCall;
using TableCandidate = TableCall::Candidate;

constexpr uint64_t kAddressMask           = 0x0000ffffffffffffull;
constexpr uint32_t kMaxCallLeafBytes      = 16u * 1024u;
constexpr uint32_t kMaxLinkedCallBytes    = 96u * 1024u; // Leaves SOPP simm16 headroom.
constexpr uint32_t kCallTableChunkBytes   = 4096u;
// s_cmp_eq_u32 reg, lit_lo; s_cbranch_scc0 next; s_cmp_eq_u32 reg+1, lit_hi;
// s_cbranch_scc0 next; s_mov_b32 reg, cont_lo; s_mov_b32 reg+1, cont_hi; s_branch clone.
constexpr uint32_t kTableArmBytes         = 44u;
constexpr uint32_t kTableArmBranchOffset  = 40u;
constexpr uint32_t kTableUnmatchedBytes   = 4u; // s_endpgm: never fall through on OOB/null.

uint64_t AlignedCallAddress(uint32_t low, uint32_t high) {
	return ((uint64_t {high} << 32u) | low) & ~uint64_t {3};
}

uint64_t AlignedCallAddress(const TableCandidate& candidate) {
	return AlignedCallAddress(candidate.low, candidate.high);
}

bool ImmediateU32(IR::Value value, uint32_t& result) {
	value = value.Resolve();
	if (!value.IsImmediate() || value.GetType() != IR::Type::U32) return false;
	result = value.U32();
	return true;
}

// Same key*stride + U32-addend form as ResourceTracking's scalar table matcher.
bool MatchTableCallOffset(IR::Value value, IR::Value& key, uint32_t& offset, uint32_t& stride) {
	using namespace IR;
	offset = 0;
	for (;;) {
		const auto* inst = value.Resolve().TryInstruction();
		if (inst == nullptr || inst->NumArgs() != 2u) return false;
		uint32_t immediate = 0;
		if (inst->GetOpcode() == ValueOpcode::ShiftLeftLogical32 &&
		    ImmediateU32(inst->Arg(1), immediate) && immediate < 32u) {
			key    = inst->Arg(0).Resolve();
			stride = 1u << immediate;
			return key.GetType() == Type::U32;
		}
		if (inst->GetOpcode() == ValueOpcode::IMul32) {
			if (ImmediateU32(inst->Arg(0), stride)) key = inst->Arg(1).Resolve();
			else if (ImmediateU32(inst->Arg(1), stride)) key = inst->Arg(0).Resolve();
			else return false;
			return stride != 0u && key.GetType() == Type::U32;
		}
		if (inst->GetOpcode() != ValueOpcode::IAdd32) return false;
		if (ImmediateU32(inst->Arg(0), immediate)) value = inst->Arg(1);
		else if (ImmediateU32(inst->Arg(1), immediate)) value = inst->Arg(0);
		else return false;
		offset += immediate;
	}
}

// Matches {pc_lo, pc_hi} loaded by SMEM from one SRT-walkable V# at key*stride + offset + imm.
// The caller keeps its GPU loads (including any payload words) untouched; refresh only enumerates
// the V#'s bounded congruence class so every in-bounds loaded pair has a linked leaf arm.
bool MatchTableCall(const IR::Program& query, IR::Value low, IR::Value high, TableCall& table) {
	using namespace IR;
	const auto* lo = low.Resolve().TryInstruction();
	const auto* hi = high.Resolve().TryInstruction();
	if (lo == nullptr || hi == nullptr || lo->GetOpcode() != ValueOpcode::ReadConstBuffer ||
	    hi->GetOpcode() != ValueOpcode::ReadConstBuffer || lo->NumArgs() != 2u ||
	    hi->NumArgs() != 2u) {
		return false;
	}
	const uint32_t lo_index = lo->Flags<MemoryFlags>().index;
	const uint32_t hi_index = hi->Flags<MemoryFlags>().index;
	if (lo_index >= query.memory_info.size() || hi_index >= query.memory_info.size()) return false;
	const auto& lo_memory = query.memory_info[lo_index];
	const auto& hi_memory = query.memory_info[hi_index];
	const auto raw_word = [](const MemoryInfo& memory) {
		return memory.kind == ResourceKind::ScalarBuffer && memory.data_bits == 32u &&
		       memory.data_dwords == 1u && !memory.typed && !memory.formatted && !memory.idxen &&
		       !memory.offen && memory.offset <= INT32_MAX && (memory.offset & 3u) == 0u;
	};
	if (!raw_word(lo_memory) || !raw_word(hi_memory) ||
	    uint64_t {lo_memory.offset} + 4u != hi_memory.offset) {
		return false;
	}
	if (!EquivalentValue(query, lo->Arg(0), hi->Arg(0)) ||
	    !EquivalentValue(query, lo->Arg(1), hi->Arg(1))) {
		return false;
	}
	const auto* handle = lo->Arg(0).Resolve().TryInstruction();
	if (handle == nullptr || handle->GetOpcode() != ValueOpcode::GetBufferResource ||
	    handle->NumArgs() != 4u) {
		return false;
	}
	Value    key;
	uint32_t dynamic_offset = 0;
	uint32_t stride         = 0;
	if (!MatchTableCallOffset(lo->Arg(1), key, dynamic_offset, stride) ||
	    !std::has_single_bit(stride) || stride < 8u || stride > kMaxCallTableStride ||
	    (dynamic_offset & 3u) != 0u || ValidateRuntimeValue(query, key, RuntimeValueType::Integer)) {
		return false;
	}
	// Both PC words must stay inside one record so U32 wrap cannot split a pair across slots.
	if (uint64_t {dynamic_offset % stride} + lo_memory.offset + 8u > stride) return false;
	for (uint32_t word = 0; word < 4u; ++word) {
		if (!ValidateRuntimeValue(query, handle->Arg(word), RuntimeValueType::Integer)) return false;
		table.descriptor[word] = handle->Arg(word);
	}
	table.stride    = stride;
	table.offset    = dynamic_offset;
	table.immediate = lo_memory.offset;
	return true;
}

template <typename ReadCode>
bool ProbeCallTable(TableCall& table, const IR::ResourcePlan& plan, ReadCode&& read_code,
                    CallRejectInfo& reject) {
	table.candidates.clear();
	std::array<uint32_t, 4> words {};
	reject = {.reason = "descriptor-walk", .stride = table.stride,
	          .detail = static_cast<uint32_t>(table.offset % table.stride) + table.immediate};
	for (uint32_t word = 0; word < 4u; ++word) {
		reject.count = word;
		if (const auto* inst = table.descriptor[word].TryInstruction()) {
			reject.words[word] = static_cast<uint32_t>(inst->GetOpcode());
		} else {
			reject.words[word] = table.descriptor[word].IsImmediate() ? 0xfffffffeu : 0xffffffffu;
		}
		if (!IR::WalkedValue(plan, table.descriptor[word], words[word])) return false;
	}
	ShaderBufferResource descriptor;
	std::memcpy(descriptor.fields, words.data(), sizeof(descriptor.fields));
	const uint64_t base = descriptor.Base48();
	const uint64_t size = descriptor.GetSize();
	reject = {.reason = "descriptor-format", .address = base, .size = size,
	          .stride = descriptor.Stride(), .count = descriptor.NumRecords(),
	          .detail = words[3], .words = words};
	if (base == 0u || (base & 3u) != 0u || base > kAddressMask || size == 0u ||
	    descriptor.Type() != 0u || descriptor.SwizzleEnabled() || descriptor.AddTid()) {
		if (base == 0u) reject.reason = "descriptor-null-base";
		else if ((base & 3u) != 0u) reject.reason = "descriptor-base-align";
		else if (size == 0u) reject.reason = "descriptor-empty";
		else if (descriptor.Type() != 0u) reject.reason = "descriptor-type";
		else if (descriptor.SwizzleEnabled()) reject.reason = "descriptor-swizzle";
		else if (descriptor.AddTid()) reject.reason = "descriptor-add-tid";
		return false;
	}
	const uint64_t stride = table.stride;
	const uint64_t first  = uint64_t {table.offset % table.stride} + table.immediate;
	reject.stride = table.stride;
	reject.detail = static_cast<uint32_t>(first);
	if (first + 8u > stride) {
		reject.reason = "slot-layout";
		return false;
	}
	// SMEM wraps dynamic U32 offsets before adding the aligned immediate; OOB slots read zero.
	const uint64_t domain    = (uint64_t {1} << 32u) / stride;
	const uint64_t available = size > first ? size - first : 0u;
	const uint64_t count     = available < 8u ? 0u : std::min(domain, (available - 8u) / stride + 1u);
	reject.count = static_cast<uint32_t>(std::min<uint64_t>(count, UINT32_MAX));
	if (count == 0u || count > kMaxCallTableRecords) {
		reject.reason = count == 0u ? "table-no-records" : "table-record-limit";
		return false;
	}

	const uint64_t chunk_records = std::max<uint64_t>(1u, kCallTableChunkBytes / stride);
	std::array<uint32_t, kCallTableChunkBytes / 4u + 2u> batch {};
	std::vector<uint64_t> unique;
	for (uint64_t row = 0; row < count;) {
		const uint64_t rows   = std::min(chunk_records, count - row);
		const uint64_t offset = row * stride;
		const uint64_t bytes  = (rows - 1u) * stride + first + 8u;
		if (offset > kAddressMask - base || bytes - 1u > kAddressMask - (base + offset) ||
		    bytes / 4u > batch.size()) {
			reject.reason  = "table-bounds";
			reject.address = base;
			reject.size    = offset + bytes;
			return false;
		}
		if (!read_code(base + offset, std::span(batch).first(bytes / 4u))) {
			reject.reason  = "table-read";
			reject.address = base + offset;
			reject.size    = bytes;
			reject.count   = static_cast<uint32_t>(row);
			return false;
		}
		for (uint64_t at = 0; at < rows; ++at) {
			const auto index = static_cast<size_t>((at * stride + first) / 4u);
			const TableCandidate candidate {batch[index], batch[index + 1u]};
			const uint64_t address = AlignedCallAddress(candidate);
			// Zero/OOB slots never match a non-null arm; valid draws only select populated slots.
			if (address == 0u) continue;
			if (std::ranges::find(table.candidates, candidate) == table.candidates.end()) {
				table.candidates.push_back(candidate);
			}
			if (std::ranges::find(unique, address) == unique.end()) {
				unique.push_back(address);
				if (unique.size() > kMaxCallTargets) {
					reject.reason = "table-target-limit";
					reject.size   = address;
					reject.count  = static_cast<uint32_t>(unique.size());
					reject.words  = {candidate.low, candidate.high,
					                 static_cast<uint32_t>(row + at),
					                 static_cast<uint32_t>(table.candidates.size())};
					return false;
				}
			}
		}
		row += rows;
	}
	// An all-null table is still linkable: the empty stub below ends at S_ENDPGM. If the
	// guest populates it later, the next refresh observes the new candidates and relinks.
	return true;
}

// Keeps the first declined span across reader-backed SRT thunks and table/leaf probes.
struct SrtReadProbe {
	void*               userdata       = nullptr;
	IR::SrtMemoryReader reader         = nullptr;
	uint64_t            failed_address = 0;
	uint64_t            failed_bytes   = 0;
};

bool ProbeSrtRead(void* opaque, uint64_t address, std::span<uint32_t> values) {
	auto& probe = *static_cast<SrtReadProbe*>(opaque);
	if (probe.reader(probe.userdata, address, values)) return true;
	if (probe.failed_bytes == 0u) {
		probe.failed_address = address;
		probe.failed_bytes   = values.size_bytes();
	}
	return false;
}

bool FitsSoppDelta(uint32_t from_pc, uint32_t to_pc) {
	const auto bytes = static_cast<int64_t>(to_pc) - (static_cast<int64_t>(from_pc) + 4);
	if ((bytes & 3) != 0) return false;
	const auto words = bytes / 4;
	return words >= INT16_MIN && words <= INT16_MAX;
}

Decoder::Instruction DecodeSynthesized(std::span<const uint32_t> words, uint32_t pc) {
	Decoder::Instruction inst;
	Decoder::DecodeInstruction(words, 0u, inst);
	if (Decoder::IsDirectBranch(inst.opcode)) inst.branch_target += pc;
	inst.pc = pc;
	return inst;
}

Decoder::Instruction MakeCompareLiteral(uint32_t sgpr, uint32_t immediate, uint32_t pc) {
	const std::array words {
	    0x80000000u | (0x7eu << 23u) | (0x06u << 16u) | (0xffu << 8u) | (sgpr & 0xffu),
	    immediate,
	};
	auto inst = DecodeSynthesized(words, pc);
	EXIT_IF(inst.opcode != Decoder::Opcode::S_CMP_EQ_U32 || inst.word_count != 2u);
	return inst;
}

Decoder::Instruction MakeMovLiteral(uint32_t sgpr, uint32_t immediate, uint32_t pc) {
	const std::array words {
	    0x80000000u | (0x7du << 23u) | ((sgpr & 0x7fu) << 16u) | (0x03u << 8u) | 0xffu,
	    immediate,
	};
	auto inst = DecodeSynthesized(words, pc);
	EXIT_IF(inst.opcode != Decoder::Opcode::S_MOV_B32 || inst.word_count != 2u);
	return inst;
}

Decoder::Instruction MakeSoppBranch(uint32_t sopp_opcode, uint32_t pc, uint32_t target) {
	EXIT_IF(!FitsSoppDelta(pc, target));
	const auto delta = (static_cast<int64_t>(target) - (static_cast<int64_t>(pc) + 4)) / 4;
	const std::array words {
	    0x80000000u | (0x7fu << 23u) | ((sopp_opcode & 0x7fu) << 16u) |
	        static_cast<uint16_t>(delta),
	};
	auto inst = DecodeSynthesized(words, pc);
	EXIT_IF(!Decoder::IsDirectBranch(inst.opcode) || inst.branch_target != target);
	return inst;
}

struct SiteLayout {
	std::vector<uint64_t>           addresses; // Unique aligned targets in first-seen order.
	std::map<uint64_t, uint32_t>    clone_pc;
	uint32_t                        stub_pc = UINT32_MAX;
};

} // namespace

void PrepareCallTargets(ShaderSource& source, const CompileOptions& options) {
	using namespace IR;
	EXIT_NOT_IMPLEMENTED(options.stage != ShaderType::Compute);
	source.wave_size = options.wave_size;
	for (uint32_t i = 0; i < source.decoded.instructions.size(); ++i) {
		if (source.decoded.instructions[i].opcode != Decoder::Opcode::S_SWAPPC_B64) continue;
		source.calls.push_back({.instruction = i});
	}
	const auto graph = CFG::BuildGraph(source.decoded);
	Program query;
	query.stage = options.stage;
	query.user_data_base = options.user_data_base;
	query.user_data_count = static_cast<uint32_t>(options.user_data.size());
	query.wave_size = options.wave_size;
	auto& block = *query.block_storage.emplace_back(std::make_unique<Block>());
	query.blocks.push_back(&block);
	struct Producer { bool ready = false; std::map<uint32_t, Value> values; };
	std::map<uint32_t, Producer> producers;
	std::function<Value(uint32_t, uint32_t)> Register;
	std::function<Value(uint32_t, Value)> Resolve = [&](uint32_t before, Value value) -> Value {
		value = value.Resolve();
		auto* inst = value.TryInstruction();
		if (inst == nullptr) return value;
		uint32_t code = UINT32_MAX;
		switch (inst->GetOpcode()) {
			case ValueOpcode::GetScalarRegister: code = static_cast<uint32_t>(inst->Arg(0).ScalarRegister()); break;
			case ValueOpcode::GetVccLo: code = 106u; break;
			case ValueOpcode::GetVccHi: code = 107u; break;
			default: break;
		}
		if (code != UINT32_MAX) {
			const auto result = Register(before, code);
			inst->ReplaceUsesWith(result);
			return result;
		}
		for (size_t i = 0; i < inst->NumArgs(); ++i) inst->SetArg(i, Resolve(before, inst->Arg(i)));
		return value;
	};
	Register = [&](uint32_t before, uint32_t code) -> Value {
		std::vector<uint32_t> crossed_calls;
		const auto definition = CFG::FindScalarDefinition(source.decoded, graph, before, code,
		                                                  source.wave_size, crossed_calls);
		// Several reaching definitions select the value on the GPU, so no SRT walk evaluates it.
		if (!definition) return Value(&block.AppendNewInst(ValueOpcode::UndefU32));
		const auto index = *definition;
		for (const auto crossed: crossed_calls) {
			std::ranges::find(source.calls, crossed, &ShaderSource::Call::instruction)->preserved_registers.set(code);
		}
		if (index == UINT32_MAX) {
			EXIT_IF(code < query.user_data_base || code - query.user_data_base >= query.user_data_count);
			return IREmitter(&block).GetUserData(static_cast<ScalarReg>(code));
		}
		auto [entry, inserted] = producers.try_emplace(index);
		auto& producer = entry->second;
		if (inserted) {
			Block translated;
			Frontend::Translator translator(query, &translated, 1u, Frontend::NoLaneSpills,
			    options.input_info.compute->float_mode);
			translator.TranslateInstruction(source.decoded.instructions[index]);
			for (const auto& inst: translated) {
				uint32_t destination = UINT32_MAX;
				Value value;
				switch (inst.GetOpcode()) {
					case ValueOpcode::SetScalarRegister:
						destination = static_cast<uint32_t>(inst.Arg(0).ScalarRegister()); value = inst.Arg(1); break;
					case ValueOpcode::SetVccLo: destination = 106u; value = inst.Arg(0); break;
					case ValueOpcode::SetVccHi: destination = 107u; value = inst.Arg(0); break;
					default: break;
				}
				if (destination != UINT32_MAX) producer.values.insert_or_assign(destination, value);
			}
			for (auto& [destination, value]: producer.values) value = Resolve(index, value);
			for (auto& inst: translated) inst.SetParent(&block);
			block.Instructions().splice(block.end(), translated.Instructions());
			producer.ready = true;
		}
		EXIT_IF(!producer.ready || !producer.values.contains(code));
		return producer.values.at(code).Resolve();
	};
	const auto make_root = [&query](Value value) {
		auto& root = query.value_storage.emplace_back(ValueOpcode::ReferenceU32);
		root.SetArg(0, value);
		return Value(&root);
	};
	for (auto& site: source.calls) {
		const auto& call = source.decoded.instructions[site.instruction];
		EXIT_NOT_IMPLEMENTED(call.src0.kind != Decoder::OperandKind::Sgpr ||
		                     call.dst.kind != Decoder::OperandKind::Sgpr ||
		                     call.src0.reg != call.dst.reg || call.dst.reg >= 105u);
		for (uint32_t i = 0; i < 2u; ++i)
			site.target[i] = make_root(Register(site.instruction, call.src0.reg + i));
	}
	// Fold shift amounts (e.g. S_LSHL's (log2(stride) & 31)) BEFORE SSA: rewriting this detached
	// scratch block to SSA replaces unwritten VGPR/EXEC reads with zero, which would falsify
	// lane-variance of ReadFirstLane keys.
	ConstantPropagationPass(query.blocks, query.wave_size);
	RemoveIdentities(query);
	for (auto& site: source.calls) {
		std::array<Value, 2> halves;
		for (uint32_t i = 0; i < 2u; ++i)
			halves[i] = site.target[i].Instruction()->Arg(0).Resolve();
		const bool walkable[2] {ValidateRuntimeValue(query, halves[0], RuntimeValueType::Integer),
		                        ValidateRuntimeValue(query, halves[1], RuntimeValueType::Integer)};
		if (walkable[0] && walkable[1]) continue; // Keep the Use-owning roots through SSA/DCE.
		TableCall table;
		const auto call_pc = source.decoded.instructions[site.instruction].pc;
		if (!walkable[0] && !walkable[1] && MatchTableCall(query, halves[0], halves[1], table)) {
			for (auto& descriptor: table.descriptor) descriptor = make_root(descriptor);
			site.table = std::move(table);
			continue;
		}
		std::array<uint32_t, 4> ops {};
		for (uint32_t i = 0; i < 2u; ++i) {
			const auto* inst = halves[i].TryInstruction();
			ops[i] = inst != nullptr ? static_cast<uint32_t>(inst->GetOpcode()) : 0xffffffffu;
			if (walkable[i]) continue;
			EXIT_IF(inst == nullptr || (inst->GetOpcode() != ValueOpcode::ReadConstBuffer &&
			                            inst->GetOpcode() != ValueOpcode::LoadBufferU32));
		}
		source.unsupported_call_pc = call_pc;
		source.call_reject = CallRejectInfo {
		    .reason  = walkable[0] != walkable[1] ? "static-half-walkable" : "static-target",
		    .call_pc = call_pc,
		    .count   = (walkable[0] ? 1u : 0u) | (walkable[1] ? 2u : 0u),
		    .words   = ops,
		};
		source.calls.clear();
		return;
	}
	RewriteToSsa(query.blocks);
	ConstantPropagationPass(query.blocks, query.wave_size);
	RemoveIdentities(query);
	EliminateDeadCode(query.blocks);
	for (auto& site: source.calls) {
		if (site.table) {
			for (auto& value: site.table->descriptor) value = value.Instruction()->Arg(0).Resolve();
		} else {
			for (auto& value: site.target) value = value.Instruction()->Arg(0).Resolve();
		}
	}
	query.value_storage.clear();
	for (auto& inst: block) {
		inst.SetParent(nullptr);
		if (inst.GetOpcode() == ValueOpcode::LoadAddressU32 || inst.GetOpcode() == ValueOpcode::ReadConstBuffer)
			inst.SetFlags(MemoryFlags {.index = inst.Flags<MemoryFlags>().index});
	}
	query.value_storage.splice(query.value_storage.end(), block.Instructions());
	source.call_targets = std::move(static_cast<ResourcePlan&>(query));
	std::vector<Value> roots;
	for (const auto& site: source.calls) {
		if (site.table) {
			roots.insert(roots.end(), site.table->descriptor.begin(), site.table->descriptor.end());
		} else {
			roots.insert(roots.end(), site.target.begin(), site.target.end());
		}
	}
	CompileSrtWalker(source.call_targets, roots);
}

const Decoder::Program& RefreshShaderSource(ShaderSource& source, const IR::SrtRuntime& runtime) {
	EXIT_IF(source.unsupported_call_pc != UINT32_MAX);
	auto& reads = source.reads;
	reads.clear();
	source.call_reject.reset();
	SrtReadProbe probe {.userdata = runtime.userdata, .reader = runtime.read_specialization_memory};
	auto observed = runtime;
	if (probe.reader != nullptr) {
		observed.userdata                   = &probe;
		observed.read_specialization_memory = &ProbeSrtRead;
	}
	std::vector<uint32_t> flat;
	const bool walked = IR::WalkSrt(source.call_targets, observed, flat, &reads);
	const auto read_code = [&](uint64_t address, std::span<uint32_t> words) {
		if (probe.reader == nullptr || !ProbeSrtRead(&probe, address, words)) return false;
		reads.emplace_back(address, words.size_bytes());
		return true;
	};
	CallRejectInfo walk_reject {
	    .reason = runtime.read_specialization_memory == nullptr ? "srt-no-reader" : "srt-walk",
	    .stride = static_cast<uint32_t>(std::min<size_t>(runtime.user_data.size(), UINT32_MAX)),
	    .count  = source.call_targets.srt_user_data,
	    .detail = static_cast<uint32_t>(std::min<size_t>(reads.size(), UINT32_MAX)),
	};
	if (!walked) {
		if (probe.failed_bytes != 0u) {
			walk_reject.reason  = "srt-read";
			walk_reject.address = probe.failed_address;
			walk_reject.size    = probe.failed_bytes;
		} else if (runtime.read_specialization_memory != nullptr) {
			if (source.call_targets.srt_code == nullptr) walk_reject.reason = "srt-no-walker";
			else if (runtime.user_data.size() < source.call_targets.srt_user_data)
				walk_reject.reason = "srt-user-data-short";
		}
	}
	CallRejectInfo reject = walk_reject;
	const auto fail_unsupported = [&](const ShaderSource::Call& site) -> const Decoder::Program& {
		source.unsupported_call_pc = source.decoded.instructions[site.instruction].pc;
		reject.call_pc    = source.unsupported_call_pc;
		source.call_reject = reject;
		source.linked.reset();
		return source.decoded;
	};
	for (auto& site: source.calls) {
		const auto call_pc = source.decoded.instructions[site.instruction].pc;
		if (site.table) {
			if (!walked) {
				reject = walk_reject;
				return fail_unsupported(site);
			}
			if (!ProbeCallTable(*site.table, source.call_targets, read_code, reject))
				return fail_unsupported(site);
			continue;
		}
		uint32_t low = 0, high = 0;
		if (!walked || !IR::WalkedValue(source.call_targets, site.target[0], low) ||
		    !IR::WalkedValue(source.call_targets, site.target[1], high))
			EXIT("shader call at pc 0x%08x has an unavailable scalar target", call_pc);
		// SWAPPC reads the old aliased pair and ignores the target's low two bits.
		const auto address = AlignedCallAddress(low, high);
		EXIT_IF(address == 0u);
		site.address = address;
	}
	const auto query_reads = reads.size();
	const auto site_addresses = [](const ShaderSource::Call& site) {
		std::vector<uint64_t> addresses;
		if (!site.table) {
			addresses.push_back(site.address);
			return addresses;
		}
		for (const auto& candidate: site.table->candidates) {
			const auto address = AlignedCallAddress(candidate);
			if (std::ranges::find(addresses, address) == addresses.end()) addresses.push_back(address);
		}
		return addresses;
	};
	if (source.linked) {
		auto& linked = *source.linked;
		bool unchanged = linked.candidates.size() == source.calls.size();
		std::map<uint64_t, std::span<const uint32_t>> verified;
		for (size_t i = 0; unchanged && i < source.calls.size(); ++i) {
			const auto& site = source.calls[i];
			if (site.table && linked.candidates[i] != site.table->candidates) {
				unchanged = false;
				break;
			}
			std::vector<const ShaderSource::Linked::Function*> functions;
			for (const auto& function: linked.functions)
				if (function.site == i) functions.push_back(&function);
			const auto addresses = site_addresses(site);
			if (functions.size() != addresses.size()) {
				unchanged = false;
				break;
			}
			for (size_t k = 0; k < addresses.size(); ++k) {
				const auto& function = *functions[k];
				const auto expected = std::span(linked.code).subspan(function.offset, function.size);
				// Identical code relocated in guest memory needs no relink, only updated reads.
				if (const auto found = verified.find(addresses[k]); found != verified.end()) {
					if (!std::ranges::equal(expected, found->second)) unchanged = false;
					continue;
				}
				linked.observed_function.resize(function.size);
				if (!read_code(addresses[k], linked.observed_function) ||
				    !std::ranges::equal(expected, linked.observed_function)) {
					unchanged = false;
					break;
				}
				verified.emplace(addresses[k], expected);
			}
		}
		if (unchanged) return linked.decoded;
		reads.resize(query_reads);
	}
	ShaderSource::Linked linked {.code = source.code, .decoded = source.decoded};
	linked.candidates.resize(source.calls.size());
	const auto& last = source.decoded.instructions.back();
	const uint32_t decoded_end = last.pc + last.word_count * sizeof(uint32_t);
	const auto first_table = std::ranges::find_if(source.calls, [](const auto& site) {
		return site.table.has_value();
	});
	if (source.code.size() > UINT32_MAX / sizeof(uint32_t)) {
		if (first_table != source.calls.end()) {
			reject = {.reason = "caller-size", .size = source.code.size() * sizeof(uint32_t)};
			return fail_unsupported(*first_table);
		}
		EXIT_IF(source.code.size() > UINT32_MAX / sizeof(uint32_t));
	}
	uint32_t caller_end =
	    std::max(decoded_end, static_cast<uint32_t>(source.code.size() * sizeof(uint32_t)));
	if (last.opcode != Decoder::Opcode::S_ENDPGM) {
		if (first_table == source.calls.end())
			EXIT_NOT_IMPLEMENTED(last.opcode != Decoder::Opcode::S_ENDPGM);
		// DecodeProgram accepts a post-ENDPGM cold tail ending in a branch plus zero padding.
		// Appending over that padding requires no branch into it and no trailing SWAPPC return.
		const auto padding = std::span(source.code).subspan(decoded_end / sizeof(uint32_t));
		const bool cold_tail =
		    (last.opcode == Decoder::Opcode::S_BRANCH || last.opcode == Decoder::Opcode::S_SETPC_B64) &&
		    std::ranges::any_of(source.decoded.instructions, [](const auto& inst) {
			    return inst.opcode == Decoder::Opcode::S_ENDPGM;
		    }) &&
		    std::ranges::all_of(padding, [](uint32_t word) { return word == 0u; }) &&
		    std::ranges::none_of(source.decoded.instructions, [decoded_end](const auto& inst) {
			    return Decoder::IsDirectBranch(inst.opcode) && inst.branch_target >= decoded_end;
		    });
		if (!cold_tail) {
			reject = {.reason = "caller-cold-tail", .size = decoded_end,
			          .stride = static_cast<uint32_t>(source.code.size() * sizeof(uint32_t)),
			          .detail = static_cast<uint32_t>(last.opcode), .words = {last.raw[0]}};
			return fail_unsupported(*first_table);
		}
		caller_end = decoded_end;
		linked.code.resize(caller_end / sizeof(uint32_t));
	}
	// Keep the caller's data/footer at native offsets. Expand leaf CFGs per call site
	// before SSA, so return edges neither require a dispatcher nor merge resource roots.
	std::map<uint64_t, std::vector<Decoder::Instruction>> functions;
	const auto decode_leaf = [&](uint64_t address, uint32_t call_pc,
	                             bool nonfatal) -> const std::vector<Decoder::Instruction>* {
		if (const auto found = functions.find(address); found != functions.end()) return &found->second;
		reject = {.reason = "leaf-decode", .address = address};
		if (nonfatal &&
		    (address > kAddressMask ||
		     address > UINT64_MAX - (uint64_t {kMaxCallLeafBytes} +
		                             Decoder::MaxInstructionRawWords * sizeof(uint32_t) * 2u))) {
			reject.reason = "leaf-address";
			return nullptr;
		}
		std::vector<Decoder::Instruction> function;
		for (uint32_t index = 0;;) {
			std::array<uint32_t, Decoder::MaxInstructionRawWords> words {};
			if (nonfatal && (uint64_t {index} * sizeof(uint32_t) > kMaxCallLeafBytes ||
			                 index > UINT32_MAX / sizeof(uint32_t) - words.size())) {
				reject.reason = "leaf-size";
				reject.size   = uint64_t {index} * sizeof(uint32_t);
				return nullptr;
			}
			EXIT_IF(index > UINT32_MAX / sizeof(uint32_t) - words.size() ||
			        address > UINT64_MAX - (uint64_t {index} + words.size()) * sizeof(uint32_t));
			uint32_t count = 1;
			Decoder::Instruction inst;
			for (;;) {
				const uint64_t read_at = address + uint64_t {index} * sizeof(uint32_t);
				if (!read_code(read_at, std::span(words).first(count))) {
					if (nonfatal) {
						reject = {.reason = "leaf-read", .address = read_at,
						          .size = uint64_t {count} * sizeof(uint32_t),
						          .count = index * uint32_t {sizeof(uint32_t)},
						          .words = {words[0]}};
						return nullptr;
					}
					EXIT("shader call at pc 0x%08x cannot read leaf code", call_pc);
				}
				// DecodeInstruction traps on Family::Unknown; guest table slots fail closed instead.
				if (nonfatal && count == 1u &&
				    Decoder::GetInstructionFamily(words[0]) == Decoder::Family::Unknown) {
					reject.reason = "leaf-encoding";
					reject.size   = index * sizeof(uint32_t);
					reject.words  = {words[0]};
					return nullptr;
				}
				inst = {};
				Decoder::DecodeInstruction(words, 0u, inst);
				if (inst.word_count <= count) break;
				count = inst.word_count;
			}
			inst.pc = index * sizeof(uint32_t);
			if (Decoder::IsDirectBranch(inst.opcode)) inst.branch_target += inst.pc;
			index += inst.word_count;
			const bool nested = inst.opcode == Decoder::Opcode::S_SWAPPC_B64 ||
			                    inst.opcode == Decoder::Opcode::S_GETPC_B64 ||
			                    inst.opcode == Decoder::Opcode::S_ENDPGM;
			if (nonfatal && (nested || inst.opcode == Decoder::Opcode::UNSUPPORTED ||
			                 inst.opcode == Decoder::Opcode::UNKNOWN)) {
				reject.reason = nested ? "leaf-nested-control" : "leaf-opcode";
				reject.size   = inst.pc;
				reject.detail = static_cast<uint32_t>(inst.opcode);
				reject.words  = {};
				std::copy_n(inst.raw, std::min<uint32_t>(inst.word_count, 4u), reject.words.begin());
				return nullptr;
			}
			EXIT_NOT_IMPLEMENTED(nested);
			function.push_back(inst);
			if (inst.opcode == Decoder::Opcode::S_SETPC_B64) break;
		}
		const uint32_t function_size = function.back().pc + function.back().word_count * sizeof(uint32_t);
		for (const auto& inst: function) {
			if (!Decoder::IsDirectBranch(inst.opcode)) continue;
			const bool on_boundary = std::ranges::binary_search(
			    function, inst.branch_target, {}, &Decoder::Instruction::pc);
			if (nonfatal && (inst.branch_target >= function_size || !on_boundary)) {
				reject.reason = !on_boundary && inst.branch_target < function_size
				                    ? "leaf-branch-misaligned"
				                    : "leaf-branch-range";
				reject.size   = inst.pc;
				reject.count  = function_size;
				reject.detail = static_cast<uint32_t>(inst.opcode);
				reject.words  = {inst.branch_target, inst.raw[0]};
				return nullptr;
			}
		}
		const auto [entry, inserted] = functions.try_emplace(address, std::move(function));
		(void)inserted;
		return &entry->second;
	};

	// Lay out every site before emitting so table calls fail closed instead of trapping on a
	// mid-instruction branch, an oversized leaf, or a SOPP simm16 overflow.
	std::vector<SiteLayout> layouts(source.calls.size());
	uint64_t next_pc = caller_end;
	for (size_t i = 0; i < source.calls.size(); ++i) {
		const auto& site = source.calls[i];
		const auto& call = source.decoded.instructions[site.instruction];
		const bool nonfatal = site.table.has_value();
		const uint32_t continuation = call.pc + call.word_count * sizeof(uint32_t);
		auto& layout = layouts[i];
		layout.addresses = site_addresses(site);
		if (nonfatal) {
			if (call.word_count != 1u) {
				reject = {.reason = "call-width", .count = call.word_count, .words = {call.raw[0]}};
				return fail_unsupported(site);
			}
			const uint64_t stub_bytes =
			    site.table->candidates.size() * uint64_t {kTableArmBytes} + kTableUnmatchedBytes;
			if (next_pc > UINT32_MAX || stub_bytes > UINT32_MAX - next_pc ||
			    !FitsSoppDelta(call.pc, static_cast<uint32_t>(next_pc))) {
				reject = {.reason = "stub-range", .address = next_pc, .size = stub_bytes,
				          .stride = caller_end,
				          .count  = static_cast<uint32_t>(site.table->candidates.size())};
				return fail_unsupported(site);
			}
			layout.stub_pc = static_cast<uint32_t>(next_pc);
			next_pc += stub_bytes;
		}
		for (const auto address: layout.addresses) {
			const auto* function = decode_leaf(address, call.pc, nonfatal);
			if (function == nullptr) return fail_unsupported(site);
			const uint32_t bytes = function->back().pc + function->back().word_count * sizeof(uint32_t);
			if (nonfatal) {
				if (next_pc > UINT32_MAX - bytes ||
				    !FitsSoppDelta(static_cast<uint32_t>(next_pc) + bytes - 4u, continuation)) {
					reject = {.reason = "return-range", .address = address, .size = next_pc,
					          .stride = caller_end, .count = bytes, .detail = continuation};
					return fail_unsupported(site);
				}
			} else {
				EXIT_IF(next_pc > UINT32_MAX - bytes);
			}
			layout.clone_pc.emplace(address, static_cast<uint32_t>(next_pc));
			next_pc += bytes;
		}
		if (nonfatal && next_pc - caller_end > kMaxLinkedCallBytes) {
			reject = {.reason = "linked-size",
			          .address = layout.addresses.empty() ? 0u : layout.addresses.back(),
			          .size = next_pc - caller_end, .stride = caller_end};
			return fail_unsupported(site);
		}
		if (nonfatal) {
			for (size_t arm = 0; arm < site.table->candidates.size(); ++arm) {
				const auto arm_pc = layout.stub_pc + static_cast<uint32_t>(arm) * kTableArmBytes;
				const auto target = layout.clone_pc.at(AlignedCallAddress(site.table->candidates[arm]));
				if (!FitsSoppDelta(arm_pc + kTableArmBranchOffset, target)) {
					reject = {.reason = "arm-range", .address = target, .size = arm_pc,
					          .count = static_cast<uint32_t>(arm)};
					return fail_unsupported(site);
				}
			}
		}
	}

	uint32_t function_pc = caller_end;
	const auto append = [&](Decoder::Instruction inst) {
		EXIT_IF(inst.pc != function_pc);
		linked.code.insert(linked.code.end(), inst.raw, inst.raw + inst.word_count);
		function_pc += inst.word_count * sizeof(uint32_t);
		linked.decoded.instructions.push_back(std::move(inst));
	};
	for (size_t i = 0; i < source.calls.size(); ++i) {
		const auto& site   = source.calls[i];
		const auto& call   = source.decoded.instructions[site.instruction];
		const auto& layout = layouts[i];
		const bool nonfatal = site.table.has_value();
		const uint32_t continuation = call.pc + call.word_count * sizeof(uint32_t);
		if (nonfatal) {
			const auto& candidates = site.table->candidates;
			auto jump = MakeSoppBranch(0x02u, call.pc, layout.stub_pc);
			EXIT_IF(call.pc / sizeof(uint32_t) >= linked.code.size());
			linked.code[call.pc / sizeof(uint32_t)] = jump.raw[0];
			linked.decoded.instructions[site.instruction] = std::move(jump);
			linked.candidates[i] = candidates;
			for (size_t arm = 0; arm < candidates.size(); ++arm) {
				const uint32_t arm_pc  = layout.stub_pc + static_cast<uint32_t>(arm) * kTableArmBytes;
				const uint32_t next    = arm_pc + kTableArmBytes;
				const uint32_t target  = layout.clone_pc.at(AlignedCallAddress(candidates[arm]));
				append(MakeCompareLiteral(call.src0.reg, candidates[arm].low, arm_pc));
				append(MakeSoppBranch(0x04u, arm_pc + 8u, next)); // s_cbranch_scc0 next
				append(MakeCompareLiteral(call.src0.reg + 1u, candidates[arm].high, arm_pc + 12u));
				append(MakeSoppBranch(0x04u, arm_pc + 20u, next)); // s_cbranch_scc0 next
				// Match SWAPPC's aliased writeback: callee and continuation observe return PC.
				append(MakeMovLiteral(call.dst.reg, continuation, arm_pc + 24u));
				append(MakeMovLiteral(call.dst.reg + 1u, 0u, arm_pc + 32u));
				append(MakeSoppBranch(0x02u, arm_pc + kTableArmBranchOffset, target)); // s_branch clone
			}
			// An OOB (all-zero) or concurrently invalidated pair must never skip the call silently.
			const std::array endpgm {0xbf810000u};
			append(DecodeSynthesized(endpgm, function_pc));
			if (!layout.addresses.empty()) {
				EXIT_IF(function_pc != layout.clone_pc.at(layout.addresses.front()));
			}
		} else {
			linked.decoded.instructions[site.instruction].branch_target =
			    layout.clone_pc.at(site.address);
		}
		for (const auto address: layout.addresses) {
			const auto& function = functions.at(address);
			const uint32_t function_size =
			    function.back().pc + function.back().word_count * sizeof(uint32_t);
			EXIT_IF(function_pc != layout.clone_pc.at(address));
			const auto function_offset = static_cast<uint32_t>(linked.code.size());
			for (auto inst: function) {
				const bool writes_pair =
				    CFG::MayWriteScalarRegister(inst, call.dst.reg, source.wave_size) ||
				    CFG::MayWriteScalarRegister(inst, call.dst.reg + 1u, source.wave_size);
				if (nonfatal && writes_pair) {
					reject = {.reason = "leaf-writes-return", .address = address, .size = inst.pc,
					          .stride = function_pc, .detail = call.dst.reg,
					          .words = {inst.raw[0], static_cast<uint32_t>(inst.opcode)}};
					return fail_unsupported(site);
				}
				EXIT_IF(writes_pair);
				for (uint32_t code = 0; code < site.preserved_registers.size(); ++code) {
					if (site.preserved_registers[code] &&
					    CFG::MayWriteScalarRegister(inst, code, source.wave_size)) {
						if (nonfatal) {
							reject = {.reason = "leaf-clobbers-live", .address = address,
							          .size = inst.pc, .stride = function_pc, .detail = code,
							          .words = {inst.raw[0], static_cast<uint32_t>(inst.opcode)}};
							return fail_unsupported(site);
						}
						EXIT("shader call at pc 0x%08x clobbers scalar target dependency s%u",
						     call.pc, code);
					}
				}
				linked.code.insert(linked.code.end(), inst.raw, inst.raw + inst.word_count);
				if (inst.opcode == Decoder::Opcode::S_SETPC_B64) {
					const bool bad_return = inst.src0.kind != Decoder::OperandKind::Sgpr ||
					                        inst.src0.reg != call.dst.reg;
					if (nonfatal && bad_return) {
						reject = {.reason = "leaf-return-reg", .address = address, .size = inst.pc,
						          .stride = function_pc, .detail = call.dst.reg,
						          .words = {inst.raw[0], inst.src0.reg,
						                    static_cast<uint32_t>(inst.src0.kind)}};
						return fail_unsupported(site);
					}
					EXIT_NOT_IMPLEMENTED(bad_return);
					inst.opcode = Decoder::Opcode::S_BRANCH;
					inst.branch_target = continuation;
				} else if (Decoder::IsDirectBranch(inst.opcode)) {
					if (nonfatal && inst.branch_target >= function_size) {
						reject = {.reason = "leaf-branch-emit", .address = address, .size = inst.pc,
						          .stride = function_pc, .count = function_size,
						          .words = {inst.branch_target, inst.raw[0]}};
						return fail_unsupported(site);
					}
					EXIT_IF(inst.branch_target >= function_size);
					inst.branch_target += function_pc;
				}
				inst.pc += function_pc;
				linked.decoded.instructions.push_back(std::move(inst));
			}
			linked.functions.push_back(
			    {static_cast<uint32_t>(i), address, function_offset,
			     static_cast<uint32_t>(function_size / sizeof(uint32_t))});
			function_pc += function_size;
		}
	}
	reads.resize(query_reads);
	std::set<uint64_t> recorded;
	for (const auto& function: linked.functions) {
		if (recorded.insert(function.address).second)
			reads.emplace_back(function.address, function.size * sizeof(uint32_t));
	}
	linked.decoded.code = linked.code;
	linked.decoded.has_linked_calls = true;
	linked.caller_words = caller_end / sizeof(uint32_t);
	if (!linked.functions.empty()) {
		linked.observed_function.resize(std::ranges::max_element(
		    linked.functions, {}, &ShaderSource::Linked::Function::size)->size);
	}

	source.linked = std::move(linked);
	++source.revision;
	return source.linked->decoded;
}

} // namespace Libs::Graphics::ShaderRecompiler
