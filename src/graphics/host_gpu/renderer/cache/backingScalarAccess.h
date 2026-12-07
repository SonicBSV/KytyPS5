#ifndef GRAPHICS_HOST_GPU_RENDERER_CACHE_BACKING_SCALAR_ACCESS_H_
#define GRAPHICS_HOST_GPU_RENDERER_CACHE_BACKING_SCALAR_ACCESS_H_

namespace Libs::Graphics {

// A host/CP fence read uses the backing alias only on GPU-owned guest pages; clean CPU pages
// and non-GPU addresses keep their ordinary mapping (and write watch).
[[nodiscard]] constexpr bool CanReadFenceBacking(bool valid_guest, bool gpu_modified) noexcept {
	return valid_guest && gpu_modified;
}

// A scalar store beside GPU-written bytes updates the backing alias without faulting the page.
// Any exact GPU-dirty overlap must still download through the normal fault/invalidate path.
[[nodiscard]] constexpr bool CanWriteLabelBacking(bool valid_guest, bool gpu_modified,
                                                  bool has_gpu_dirty) noexcept {
	return valid_guest && gpu_modified && !has_gpu_dirty;
}

} // namespace Libs::Graphics

#endif // GRAPHICS_HOST_GPU_RENDERER_CACHE_BACKING_SCALAR_ACCESS_H_
