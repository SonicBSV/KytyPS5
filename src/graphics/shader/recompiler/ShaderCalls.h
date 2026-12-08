#pragma once

#include <cstdint>

namespace Libs::Graphics::ShaderRecompiler {

struct CompileOptions;
struct ShaderSource;

// Bounded V# call tables fail closed (unsupported_call_pc -> skip dispatch) past these limits.
inline constexpr uint32_t kMaxCallTableRecords = 256u;
inline constexpr uint32_t kMaxCallTableStride  = 256u;
inline constexpr uint32_t kMaxCallTargets      = 16u;

void PrepareCallTargets(ShaderSource& source, const CompileOptions& options);

} // namespace Libs::Graphics::ShaderRecompiler
