#include "doctest/doctest.h"
#include "rackbridge/bridge/buffer_request.h"
#include <cstdint>
#include <string>
#include <vector>

using namespace rackbridge::bridge;

namespace {

// A device's buffer HAL that records every call in order; each step can fail, and the read-back can report another size.
struct FakeHal {
  uint32_t lo{16}, hi{4096}, buffer{256};
  bool rangeFails{false}, setFails{false}, getFails{false};
  uint32_t reports{0};   // != 0: the read-back reports this instead of the buffer
  std::vector<std::string> calls;
  BufferHal hal() {
    BufferHal h;
    h.range = [this](uint32_t& a, uint32_t& b) {
      calls.push_back("range");
      if (rangeFails) return false;
      a = lo;
      b = hi;
      return true;
    };
    h.set = [this](uint32_t frames) {
      calls.push_back("set " + std::to_string(frames));
      if (setFails) return false;
      buffer = frames;
      return true;
    };
    h.get = [this](uint32_t& frames) {
      calls.push_back("get");
      if (getFails) return false;
      frames = reports != 0 ? reports : buffer;
      return true;
    };
    return h;
  }
};

using Calls = std::vector<std::string>;

}  // namespace

TEST_CASE("Task 15b: requestBufferFrames sets the size once and reads it back once") {
  FakeHal f;
  CHECK(requestBufferFrames(f.hal(), "ES-8", 128) == "");
  CHECK(f.calls == Calls{"range", "set 128", "get"});
  CHECK(f.buffer == 128);
  // The range's ends are allowed; a size the device already has is set all the same (one set, one read).
  for (uint32_t frames : {16u, 4096u, 128u}) {
    FakeHal g;
    g.buffer = 128;
    CHECK(requestBufferFrames(g.hal(), "ES-8", frames) == "");
    CHECK(g.calls == Calls{"range", "set " + std::to_string(frames), "get"});
  }
}

TEST_CASE("Task 15b: each of requestBufferFrames' five failures gives its own text and calls nothing after it") {
  {
    FakeHal f;
    f.rangeFails = true;
    CHECK(requestBufferFrames(f.hal(), "ES-8", 128) == "'ES-8': cannot read its buffer range");
    CHECK(f.calls == Calls{"range"});
  }
  {
    FakeHal f;
    f.lo = 32;
    f.hi = 2048;
    CHECK(requestBufferFrames(f.hal(), "ES-8", 16) == "'ES-8': buffer 16 frames is outside its range 32\xE2\x80\x93" "2048");
    CHECK(f.calls == Calls{"range"});
    f.calls.clear();
    CHECK(requestBufferFrames(f.hal(), "ES-8", 4096) == "'ES-8': buffer 4096 frames is outside its range 32\xE2\x80\x93" "2048");
    CHECK(f.calls == Calls{"range"});
    CHECK(f.buffer == 256);
  }
  {
    FakeHal f;
    f.setFails = true;
    CHECK(requestBufferFrames(f.hal(), "ES-8", 128) == "'ES-8': buffer 128 frames could not be set");
    CHECK(f.calls == Calls{"range", "set 128"});
  }
  {
    FakeHal f;
    f.getFails = true;
    CHECK(requestBufferFrames(f.hal(), "ES-8", 128) == "'ES-8': cannot read its buffer back after setting 128 frames");
    CHECK(f.calls == Calls{"range", "set 128", "get"});
  }
  {
    FakeHal f;
    f.reports = 256;
    CHECK(requestBufferFrames(f.hal(), "ES-8", 128) == "'ES-8': buffer 128 frames did not take (it reports 256)");
    CHECK(f.calls == Calls{"range", "set 128", "get"});
  }
}
