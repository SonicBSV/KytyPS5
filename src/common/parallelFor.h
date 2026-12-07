#ifndef KYTY_COMMON_PARALLELFOR_H_
#define KYTY_COMMON_PARALLELFOR_H_

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <thread>
#include <vector>

namespace Common {

// Picks the worker count from the CPUs the calling thread may use and the physical core count.
// Halving logical CPUs only makes sense for SMT: on a CPU without SMT (e.g. i7-9700F, 8 cores /
// 8 threads) every physical core is usable. When topology is unknown (physical_cores == 0), keep
// the conservative half-logical default.
[[nodiscard]] constexpr size_t ChooseParallelThreads(size_t available_logical,
                                                     size_t physical_cores) {
	const auto logical = std::max<size_t>(available_logical, 1);
	if (physical_cores == 0) {
		return std::max<size_t>(logical / 2, 1);
	}
	return std::min(logical, physical_cores);
}

// One worker per physical core within the calling thread's current affinity mask (at least one).
size_t ParallelThreads();

// Calls job(i) for every i below count on up to ParallelThreads() threads, the caller included.
template <typename Job>
void ParallelFor(size_t count, const Job& job) {
	if (count == 0) {
		return;
	}
	const auto threads = std::min(count, ParallelThreads());
	if (threads <= 1) {
		for (size_t i = 0; i < count; i++) {
			job(i);
		}
		return;
	}
	std::atomic_size_t next = 0;
	const auto         work = [&] {
		for (auto i = next.fetch_add(1, std::memory_order_relaxed); i < count;
		     i      = next.fetch_add(1, std::memory_order_relaxed)) {
			job(i);
		}
	};
	std::vector<std::jthread> helpers;
	helpers.reserve(threads - 1);
	for (size_t i = 1; i < threads; i++) {
		helpers.emplace_back(work);
	}
	work();
}

} // namespace Common

#endif // KYTY_COMMON_PARALLELFOR_H_
