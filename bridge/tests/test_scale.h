// Size of the large property tests and sweeps under a sanitizer.
//
// ThreadSanitizer (and, less so, AddressSanitizer) slow these tests by 10x or more, and scripts/check.sh gives the whole
// bridge section a hard timeout. Under TSan or ASan a test divides its repeat counts (cycles per seed, seeded sequences,
// runs) by `kDivisor`; every seed, layout and mechanism stays in, only the number of repeats falls. A normal build (and
// the UBSan one) keeps the full sizes exactly: kDivisor is 1 and every helper below is the identity.
//
// A test that asserts how often something happened (a non-vacuity check) passes the full threshold through `atLeast`,
// which divides it by the same factor (never below 1).
#pragma once

#include <cstddef>
#include <utility>
#include <vector>

#if defined(__has_feature)
#if __has_feature(thread_sanitizer) || __has_feature(address_sanitizer)
#define RB_TEST_SANITIZED 1
#endif
#endif
#if defined(__SANITIZE_THREAD__) || defined(__SANITIZE_ADDRESS__)
#define RB_TEST_SANITIZED 1
#endif

namespace rbtest {

#ifdef RB_TEST_SANITIZED
constexpr bool kSanitized = true;
constexpr int kDivisor = 16;
#else
constexpr bool kSanitized = false;
constexpr int kDivisor = 1;
#endif

// A repeat count: `full` in a normal build, `weight` / `kDivisor` of it (at least 1) under a sanitizer. A cheap test
// passes a larger weight (1 <= weight <= kDivisor) and keeps more of its size.
constexpr int scaled(int full, int weight = 1) {
  return kDivisor == 1 ? full : (full * weight / kDivisor > 0 ? full * weight / kDivisor : 1);
}

// A lower bound on a count that grows with the repeat count: the same fraction of `full` (at least 1).
constexpr int atLeast(int full, int weight = 1) { return scaled(full, weight); }

// A list of seeded cases thinned to every (`kDivisor` / 2)th one, so 16 become 2 (the first, an empty case, always stays).
template <typename T>
void thin(std::vector<T>& v) {
  if (kDivisor == 1) return;
  std::vector<T> keep;
  for (std::size_t i = 0; i < v.size(); i += std::size_t(kDivisor / 2)) keep.push_back(std::move(v[i]));
  v = std::move(keep);
}

}  // namespace rbtest
