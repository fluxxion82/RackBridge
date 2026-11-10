// Run by build.sh: xcrun clang++ -std=c++17 -Wall -Wextra -Werror test_spike_math.cpp. No device.
#include "spike_math.h"

#include <cmath>
#include <cstdio>
#include <limits>

static int failures = 0;

static void check(bool ok, const char* what) {
  if (!ok) {
    std::printf("FAIL: %s\n", what);
    ++failures;
  }
}

static bool near(double a, double b, double tol) { return std::fabs(a - b) <= tol; }

int main() {
  // The shared vector (the same numbers are in test_analyse.py's test_shared_vector): sample time 1000 at host tick
  // 1e9 + 5, a 1e9 ticks/s clock, 48 kHz, T a quarter of a second later: 1000 + 12000 = 13000 frames.
  const uint64_t host = 1000000005ull;
  const uint64_t T = host + 250000000ull;
  check(near(spike::frameAtHost(1000.0, host, 1.0, 48000.0, 1e9, T), 13000.0, 1e-9), "scalar 1 hand value");

  // A T before the cycle's host time is earlier: 1000 - 12000.
  check(near(spike::frameAtHost(1000.0, T, 1.0, 48000.0, 1e9, host), -11000.0, 1e-9), "T before the host time");

  // Scalar 1.0001: the device runs slow (more host ticks per frame), so T is 0.01 % fewer frames ahead.
  const double ahead1 = spike::frameAtHost(1000.0, host, 1.0, 48000.0, 1e9, T) - 1000.0;
  const double ahead2 = spike::frameAtHost(1000.0, host, 1.0001, 48000.0, 1e9, T) - 1000.0;
  check(near(ahead2, ahead1 / 1.0001, 1e-9), "scalar 1.0001 hand value (12000 / 1.0001)");
  check(near(ahead2, 11998.80011998800, 1e-6), "scalar 1.0001 absolute value");
  check(near(ahead2 / ahead1, 1.0 - 0.0001 / 1.0001, 1e-12), "scalar 1.0001 is 0.01 % fewer frames ahead");
  check(near(spike::frameAtHost(1000.0, host, 1.0001, 48000.0, 1e9, T), 12998.80011998800, 1e-6), "shared vector, scalar 1.0001");

  // A 24 MHz host clock and 44.1 kHz: 1 s ahead is 44100 frames.
  check(near(spike::frameAtHost(0.0, 7, 1.0, 44100.0, 24e6, 7 + 24000000ull), 44100.0, 1e-9), "24 MHz clock");

  // effectiveScalar: 1 for 0, NaN, infinity, negative and the flag unset; the value when valid.
  const uint32_t valid = kAudioTimeStampRateScalarValid;
  const double nan = std::numeric_limits<double>::quiet_NaN();
  check(spike::effectiveScalar(valid, 0.0) == 1.0, "scalar 0 gives 1");
  check(spike::effectiveScalar(valid, nan) == 1.0, "scalar NaN gives 1");
  check(spike::effectiveScalar(valid, std::numeric_limits<double>::infinity()) == 1.0, "scalar inf gives 1");
  check(spike::effectiveScalar(valid, -1.0) == 1.0, "negative scalar gives 1");
  check(spike::effectiveScalar(0, 1.0001) == 1.0, "flag unset gives 1");
  check(spike::effectiveScalar(kAudioTimeStampSampleTimeValid | kAudioTimeStampHostTimeValid, 1.0001) == 1.0,
        "other flags only gives 1");
  check(spike::effectiveScalar(valid, 1.0001) == 1.0001, "valid scalar passes");
  check(spike::effectiveScalar(valid | kAudioTimeStampSampleTimeValid, 0.9999) == 0.9999, "valid scalar with other flags");

  // The overrun spin: 30 % over a 64-frame period at 48 kHz on a 24 MHz clock is 1.3 * 32000 = 41600 ticks; 300 % is 4 x.
  check(spike::overrunSpinTicks(30.0, 64.0, 48000.0, 24e6) == 41600ull, "overrun spin 30 %");
  check(spike::overrunSpinTicks(300.0, 256.0, 48000.0, 24e6) == 512000ull, "overrun spin 300 %");
  check(spike::overrunSpinTicks(0.0, 256.0, 48000.0, 24e6) == 128000ull, "overrun spin 0 % is one period");
  // The deadline counts from inNow, capped at entry + spin when inNow lies after the entry.
  check(spike::overrunDeadline(1000, 1050, 500) == 1500ull, "deadline from inNow");
  check(spike::overrunDeadline(9000000, 1050, 500) == 1550ull, "a future inNow is capped at entry + spin");
  check(spike::isOverrunCycle(400, 400) && spike::isOverrunCycle(800, 400), "every 400th cycle");
  check(!spike::isOverrunCycle(0, 400) && !spike::isOverrunCycle(399, 400) && !spike::isOverrunCycle(401, 400), "not the others");
  check(!spike::isOverrunCycle(5, 0), "every 0 is never");

  if (failures == 0) std::printf("test_spike_math: all checks passed\n");
  return failures == 0 ? 0 : 1;
}
