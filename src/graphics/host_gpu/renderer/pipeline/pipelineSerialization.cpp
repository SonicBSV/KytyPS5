#include "graphics/host_gpu/renderer/pipeline/pipelineCache.h"
#include "graphics/host_gpu/renderer/pipeline/shaderStoreFormat.h"

#include "common/logging/log.h"
#include "common/parallelFor.h"
#include "common/stringUtils.h"
#include "graphics/host_gpu/vulkanCommon.h"
#include "graphics/shader/recompiler/ShaderRecompiler.h"
#include "graphics/shader/recompiler/ir/Serialize.h"

#include <algorithm>
#include <chrono>
#include <cstring>
#include <fmt/format.h>
#include <limits>
#include <ranges>
#include <xxhash.h>
#include <zstd.h>

// The shader store: a header, then zstd-compressed records of everything a run created first.
// Records are only appended, so a store cut short by a crash keeps every complete record.
namespace Libs::Graphics {

namespace {

using ShaderRecompiler::IR::IoAll;
using ShaderRecompiler::IR::Reader;
using ShaderRecompiler::IR::Writer;

enum class Record : uint8_t { Module, GraphicsPipeline, TessellationLayout };

// Precedes each record's zstd frame.
struct Frame {
	uint32_t compressed_size = 0;
	uint32_t raw_size        = 0;
	uint64_t checksum        = 0; // XXH3 of the compressed bytes.
};

// What every record depends on besides its own fields. Independent of the executable's mtime:
// relinking without a translator/profile change keeps the store valid.
ShaderStoreHeaderInputs StoreHeaderInputs(const GraphicContext& graphics) {
	return {.profile = SpirvProfile(graphics),
	        .max_compute_shared_memory =
	            graphics.GetPhysicalDeviceProperties().limits.maxComputeSharedMemorySize};
}

// Record fields, shared by writing and reading.
template <class S, class Key> void IoKey(S& io, Key& key) {
	auto& [stage, hash, user_data_count, static_state] = key;
	IoAll(io, stage, hash, user_data_count, static_state);
}

template <class S, class Module> void IoModule(S& io, Module& stage) {
	// The handle comes from the SPIR-V; stored programs have no function code.
	auto& [id, handle, info, specialization, function_code, rect_parameters, mesh_task] = stage;
	IoAll(io, id, info, specialization, rect_parameters, mesh_task);
}

} // namespace

void ShaderStoreWriter::Open(const std::filesystem::path& path, std::span<const uint8_t> header,
                             uint64_t kept) {
	Common::File::CreateDirectories(path.parent_path());
	if (kept == 0) {
		if (m_file.Create(path)) {
			m_file.Write(header.data(), static_cast<uint32_t>(header.size()));
		}
	} else if (m_file.Open(path, Common::File::Mode::ReadWrite)) {
		m_file.Truncate(kept);
		m_file.Seek(kept);
	}
}

ShaderStoreWriter::ShaderStoreWriter() {
	m_thread = std::jthread([this](std::stop_token stop) {
		std::unique_lock lock(m_mutex);
		// Once stop is requested the wait returns false only when the queue is empty.
		while (m_ready.wait(lock, stop, [this] { return !m_jobs.empty(); })) {
			const auto job = std::move(m_jobs.front());
			m_jobs.pop();
			lock.unlock();
			job();
			lock.lock();
		}
	});
}

void ShaderStoreWriter::Append(std::vector<uint8_t>&& record) {
	EXIT_IF(record.empty() || record.size() > std::numeric_limits<uint32_t>::max());
	Post([this, record = std::move(record)] {
		if (m_file.IsInvalid()) {
			return;
		}
		std::vector<uint8_t> bytes(sizeof(Frame) + ZSTD_compressBound(record.size()));
		const auto size = ZSTD_compress(bytes.data() + sizeof(Frame), bytes.size() - sizeof(Frame),
		                                record.data(), record.size(), 3);
		EXIT_IF(ZSTD_isError(size));
		const Frame frame {.compressed_size = static_cast<uint32_t>(size),
		                   .raw_size        = static_cast<uint32_t>(record.size()),
		                   .checksum        = XXH3_64bits(bytes.data() + sizeof(Frame), size)};
		std::memcpy(bytes.data(), &frame, sizeof(frame));
		// A failed write leaves a partial record; the next run drops it and everything after it.
		m_file.Write(bytes.data(), static_cast<uint32_t>(sizeof(Frame) + size));
	});
}

void ShaderStoreWriter::Post(Common::UniqueFunction<void>&& job) {
	{
		std::scoped_lock lock(m_mutex);
		m_jobs.push(std::move(job));
	}
	m_ready.notify_one();
}

void PipelineCache::WarmUp(const std::filesystem::path& path) {
	if (path.empty()) {
		return;
	}
	const auto           header       = EncodeShaderStoreHeader(StoreHeaderInputs(m_graphics));
	const auto           start        = std::chrono::steady_clock::now();
	const auto           path_text    = Common::PathToString(path);
	const bool           file_existed = Common::File::IsFileExisting(path);
	std::vector<uint8_t> bytes;
	if (Common::File file; file_existed && file.Open(path, Common::File::Mode::Read)) {
		EXIT_IF(file.Size() > std::numeric_limits<uint32_t>::max());
		bytes.resize(file.Size());
		uint32_t read = 0;
		file.Read(bytes.data(), static_cast<uint32_t>(bytes.size()), &read);
		bytes.resize(read);
	}
	Log::WriteToConsoleAndLog(fmt::format(
	    "Shader cache: compiling shaders and pipelines from {} ({:.1f} MB) with {} threads\n",
	    path_text, static_cast<double>(bytes.size()) / 1'000'000.0, Common::ParallelThreads()));
	const auto check = file_existed
	                       ? CheckShaderStoreHeader(bytes, StoreHeaderInputs(m_graphics))
	                       : ShaderStoreHeaderCheck {};
	const bool reusable = check.Reusable();
	auto       records  = std::span<const uint8_t>(bytes);
	size_t     loaded_records = 0;
	if (reusable) {
		records = records.subspan(check.header_size);
		std::string stop_reason;
		while (LoadRecord(records, &stop_reason)) {
			++loaded_records;
		}
		if (!records.empty()) {
			Log::WriteToConsoleAndLog(fmt::format(
			    "Shader cache: dropped {} trailing bytes at offset {} after {} records: {}\n",
			    records.size(), bytes.size() - records.size(), loaded_records, stop_reason));
		}
	} else if (file_existed) {
		Log::WriteToConsoleAndLog(fmt::format("Shader cache: resetting {} ({} bytes): {}\n",
		                                      path_text, bytes.size(), check.Summary()));
	} else {
		Log::WriteToConsoleAndLog(fmt::format(
		    "Shader cache: new store {} (schema={} translator={})\n", path_text,
		    kShaderStoreSchema, kShaderStoreTranslatorRevision));
	}
	// A damaged record ends the store; the records before it stay.
	m_store.Open(path, header, reusable ? bytes.size() - records.size() : 0);

	const auto modules = MapModules();
	std::vector<Common::UniqueFunction<void>> jobs;
	jobs.reserve(m_graphics_pipelines.size() + modules.size());
	for (auto& node: m_graphics_pipelines) {
		jobs.emplace_back([this, &modules, &node] {
			CreateGraphicsPipeline(node.second, node.first, modules);
		});
	}
	// A compute pipeline depends only on its module.
	for (const auto* module: modules | std::views::values) {
		if (module != nullptr && module->info.stage == ShaderType::Compute) {
			jobs.emplace_back([this, module, &pipeline = m_compute_pipelines[module->id]] {
				CreatePipelineInternal(m_graphics, pipeline, *module, m_driver_cache);
			});
		}
	}
	Common::ParallelFor(jobs.size(), [&](size_t i) { jobs[i](); });
	// A key with a stage missing from the store keeps no pipeline.
	std::erase_if(m_graphics_pipelines,
	              [](const auto& entry) { return entry.second.pipeline == nullptr; });
	if (!m_graphics_pipelines.empty() || !m_compute_pipelines.empty()) {
		CheckpointDriverCache();
	}
	const auto cs_modules = std::ranges::count_if(
	    modules | std::views::values,
	    [](const ShaderModule* m) { return m != nullptr && m->info.stage == ShaderType::Compute; });
	Log::WriteToConsoleAndLog(fmt::format(
	    "Shader cache: loaded {} programs, {} modules ({} CS), {} pipelines ({} CS) from {} "
	    "records in {} ms\n",
	    m_program_cache.size(), modules.size() - 1, cs_modules,
	    m_graphics_pipelines.size() + m_compute_pipelines.size(), m_compute_pipelines.size(),
	    loaded_records,
	    std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() -
	                                                          start)
	        .count()));
}

bool PipelineCache::LoadRecord(std::span<const uint8_t>& records, std::string* stop_reason) {
	const auto stop = [&](std::string reason) {
		if (stop_reason != nullptr) *stop_reason = std::move(reason);
		return false;
	};
	if (records.empty()) {
		return stop("end-of-store");
	}
	Frame frame;
	if (records.size() < sizeof(frame)) {
		return stop(fmt::format("short-frame-header({}B<{}B)", records.size(), sizeof(frame)));
	}
	std::memcpy(&frame, records.data(), sizeof(frame));
	if (records.size() - sizeof(frame) < frame.compressed_size) {
		return stop(fmt::format("short-frame-payload(have={}B need={}B)",
		                        records.size() - sizeof(frame), frame.compressed_size));
	}
	const auto compressed = records.subspan(sizeof(frame), frame.compressed_size);
	if (XXH3_64bits(compressed.data(), compressed.size()) != frame.checksum) {
		return stop("frame-checksum");
	}
	const auto content_size = ZSTD_getFrameContentSize(compressed.data(), compressed.size());
	if (content_size != frame.raw_size) {
		if (content_size == ZSTD_CONTENTSIZE_ERROR) return stop("zstd-frame-header");
		if (content_size == ZSTD_CONTENTSIZE_UNKNOWN) return stop("zstd-content-size-unknown");
		return stop(fmt::format("zstd-content-size(frame={} zstd={})", frame.raw_size,
		                        content_size));
	}
	if (frame.raw_size == 0) {
		return stop("empty-record");
	}
	std::vector<uint8_t> raw(frame.raw_size);
	const auto decoded =
	    ZSTD_decompress(raw.data(), raw.size(), compressed.data(), compressed.size());
	if (decoded != raw.size()) {
		return stop(ZSTD_isError(decoded)
		                ? fmt::format("zstd-decompress({})", ZSTD_getErrorName(decoded))
		                : fmt::format("zstd-decoded-size(got={} want={})", decoded, raw.size()));
	}
	Reader reader {.bytes = raw, .insts = {}, .ok = true};
	auto   type = Record::Module;
	const auto incomplete = [&](const char* kind) {
		return !reader.ok ? stop(fmt::format("truncated-{}-record", kind))
		                  : stop(fmt::format("trailing-{}-record({}B)", kind, reader.bytes.size()));
	};
	const auto complete = [&] { return reader.ok && reader.bytes.empty(); };
	IoAll(reader, type);
	switch (type) {
		case Record::Module: {
			ProgramKey            key;
			std::vector<uint8_t>  plan;
			ShaderModule          module;
			std::vector<uint32_t> spirv;
			IoKey(reader, key);
			IoAll(reader, plan);
			IoModule(reader, module);
			IoAll(reader, spirv);
			if (!complete()) {
				return incomplete("module");
			}
			const auto key_stage = key.stage;
			const auto key_hash  = key.hash;
			const auto [program, inserted] = m_program_cache.try_emplace(std::move(key));
			if (inserted &&
			    !ShaderRecompiler::IR::LoadResourcePlan(plan, program->second.resource_plan)) {
				m_program_cache.erase(program);
				return stop(fmt::format("bad-resource-plan(stage={} hash=0x{:016x})",
				                        static_cast<unsigned>(key_stage), key_hash));
			}
			if (std::ranges::find(program->second.modules, module.id, &ShaderModule::id) !=
			    program->second.modules.end()) {
				Log::WriteToConsoleAndLog(fmt::format(
				    "Shader cache: skipping duplicate module id=0x{:016x} stage={} "
				    "hash=0x{:016x}\n",
				    module.id, ShaderRecompiler::StageName(module.info.stage), key_hash));
				break;
			}
			module.module = CompileSPV(spirv, m_graphics.device);
			program->second.modules.push_back(std::move(module));
			break;
		}
		case Record::GraphicsPipeline: {
			GraphicsPipelineKey key;
			reader.Raw(&key, sizeof(key));
			if (!complete()) {
				return incomplete("graphics-pipeline");
			}
			// WarmUp creates the pipeline once every record is loaded.
			m_graphics_pipelines.try_emplace(key);
			break;
		}
		case Record::TessellationLayout: {
			uint64_t                    key = 0;
			ShaderTessellationInputInfo layout;
			IoAll(reader, key, layout);
			if (!complete()) {
				return incomplete("tessellation-layout");
			}
			m_tess_layouts.try_emplace(key, layout);
			break;
		}
		default: return stop(fmt::format("unknown-record-type({})", static_cast<unsigned>(type)));
	}
	records = records.subspan(sizeof(frame) + compressed.size());
	return true;
}

// Records are encoded here, since programs and modules change later.
void PipelineCache::StoreModule(const ProgramKey& key, const Program& program,
                                const ShaderModule& module, const std::vector<uint32_t>& spirv) {
	if (!m_store) {
		return;
	}
	Writer record;
	IoAll(record, Record::Module);
	IoKey(record, key);
	IoAll(record, ShaderRecompiler::IR::SaveResourcePlan(program.resource_plan));
	IoModule(record, module);
	IoAll(record, spirv);
	m_store.Append(std::move(record.bytes));
}

void PipelineCache::StorePipeline(const GraphicsPipelineKey& key) {
	if (!m_store) {
		return;
	}
	Writer record;
	IoAll(record, Record::GraphicsPipeline);
	record.Raw(&key, sizeof(key));
	m_store.Append(std::move(record.bytes));
}

void PipelineCache::StoreLayout(uint64_t key, const ShaderTessellationInputInfo& layout) {
	if (!m_store) {
		return;
	}
	Writer record;
	IoAll(record, Record::TessellationLayout, key, layout);
	m_store.Append(std::move(record.bytes));
}

PipelineCache::ModuleMap PipelineCache::MapModules() const {
	ModuleMap modules {{0, nullptr}};
	for (const auto& program: m_program_cache | std::views::values) {
		for (const auto& module: program.modules) {
			modules.emplace(module.id, &module);
		}
	}
	return modules;
}

bool PipelineCache::CreateGraphicsPipeline(Pipeline& pipeline, const GraphicsPipelineKey& key,
                                           const ModuleMap& modules) {
	std::array<const ShaderModule*, 4> stages {};
	for (size_t i = 0; i < stages.size(); i++) {
		const auto found = modules.find(key.stage_ids[i]);
		if (found == modules.end()) {
			return false;
		}
		stages[i] = found->second;
	}
	CreatePipelineInternal(m_graphics, pipeline, key, stages, m_driver_cache);
	return true;
}

} // namespace Libs::Graphics
