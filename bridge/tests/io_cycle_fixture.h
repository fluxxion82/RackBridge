#pragma once
// Fake HAL inputs for runIoCycle(): timestamps and an AudioBufferList with any buffer layout. Allocates; build
// everything before a counted region.
#include <CoreAudio/CoreAudioTypes.h>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <vector>
#include "rackbridge/bridge/io_cycle.h"

namespace iofix {

constexpr UInt32 kOutFlags = kAudioTimeStampSampleTimeValid | kAudioTimeStampHostTimeValid;
constexpr float kUntouched = -7.f;

inline AudioTimeStamp outTs(double sample, UInt32 flags = kOutFlags, double rateScalar = 1.0, UInt64 host = 2'000'000) {
  AudioTimeStamp t{};
  t.mSampleTime = sample;
  t.mHostTime = host;
  t.mRateScalar = rateScalar;
  t.mFlags = flags;
  return t;
}
inline AudioTimeStamp inTs(double sample, UInt32 flags = kAudioTimeStampSampleTimeValid | kAudioTimeStampHostTimeValid) {
  AudioTimeStamp t{};
  t.mSampleTime = sample;
  t.mHostTime = 1'500'000;
  t.mFlags = flags;
  return t;
}
inline AudioTimeStamp nowTs(UInt32 flags = kAudioTimeStampHostTimeValid, UInt64 host = 1'000'000) {
  AudioTimeStamp t{};
  t.mHostTime = host;
  t.mFlags = flags;
  return t;
}

struct BufSpec {
  UInt32 channels;
  UInt32 frames;
  bool nullData{false};
  UInt32 extraBytes{0};   // added to mDataByteSize: an odd size
};

// The HAL side: a buffer list with the given layout, every sample kUntouched.
struct HalBuffers {
  std::vector<std::max_align_t> raw;
  std::vector<std::vector<float>> data;
  AudioBufferList* abl{nullptr};
  explicit HalBuffers(const std::vector<BufSpec>& specs) {
    const size_t bytes = offsetof(AudioBufferList, mBuffers) + (specs.empty() ? 1 : specs.size()) * sizeof(AudioBuffer);
    raw.resize((bytes + sizeof(std::max_align_t) - 1) / sizeof(std::max_align_t));
    abl = reinterpret_cast<AudioBufferList*>(raw.data());
    abl->mNumberBuffers = UInt32(specs.size());
    data.resize(specs.size());
    for (size_t i = 0; i < specs.size(); ++i) {
      const BufSpec& s = specs[i];
      data[i].assign(size_t(s.channels) * s.frames + s.extraBytes / sizeof(float) + 1, kUntouched);
      AudioBuffer& b = abl->mBuffers[i];
      b.mNumberChannels = s.channels;
      b.mDataByteSize = UInt32(size_t(s.channels) * s.frames * sizeof(float) + s.extraBytes);
      b.mData = s.nullData ? nullptr : data[i].data();
    }
  }
  float at(size_t buf, UInt32 frame, UInt32 ch) const { return data[buf][size_t(frame) * abl->mBuffers[buf].mNumberChannels + ch]; }
  void set(size_t buf, UInt32 frame, UInt32 ch, float v) { data[buf][size_t(frame) * abl->mBuffers[buf].mNumberChannels + ch] = v; }
};

// The client side: scratch and a render callback that writes a marker per channel and frame.
inline float marker(int ch, int frame) { return float(ch * 10000 + frame + 1); }
struct Client {
  std::vector<std::vector<float>> scratch;
  std::vector<float*> ptrs;
  rackbridge::bridge::IoCycleState st;
  rackbridge::bridge::TimingSeqLock seq;
  int renders{0};
  rackbridge::bridge::CycleInfo lastCycle;
  rackbridge::bridge::InputBlock lastInput;
  std::vector<std::vector<float>> inScratch;   // M4: the input side's scratch, kInputs x capacity
  std::vector<float*> inPtrs;
  rackbridge::bridge::RenderFn render;
  // maxFrames: the device's maximum buffer size the client read at start (4096 unless a test says otherwise).
  Client(int nChans, int capacity, double sampleRate = 48000.0, uint32_t maxFrames = 4096)
      : scratch(size_t(nChans), std::vector<float>(size_t(capacity), 0.f)),
        inScratch(size_t(rackbridge::bridge::InputBlock::kInputs), std::vector<float>(size_t(capacity), kUntouched)) {
    for (auto& v : scratch) ptrs.push_back(v.data());
    for (auto& v : inScratch) inPtrs.push_back(v.data());
    st.inScratch = inPtrs.data();
    st.scratch = ptrs.data();
    st.nChans = nChans;
    st.capacity = capacity;
    st.sampleRate = sampleRate;
    st.maxFrames = maxFrames;
    render = [this](const rackbridge::bridge::CycleInfo& c, const rackbridge::bridge::InputBlock& in, float* const* chans, int n) {
      ++renders;
      lastCycle = c;
      lastInput = in;
      for (int ch = 0; ch < n; ++ch)
        for (int f = 0; f < c.frames; ++f) chans[ch][f] = marker(ch, f);
    };
  }
  rackbridge::bridge::IoCycleResult run(const AudioTimeStamp* now, const AudioTimeStamp* out, AudioBufferList* abl,
                                        uint32_t generation = 3, uint64_t entry = 5) {
    return rackbridge::bridge::runIoCycle(now, nullptr, nullptr, out, abl, entry, generation, st, render, seq);
  }
  // M4: a duplex cycle, with the HAL's input list and input timestamp.
  rackbridge::bridge::IoCycleResult runDuplex(const AudioTimeStamp* now, const AudioBufferList* in, const AudioTimeStamp* inTime,
                                              const AudioTimeStamp* out, AudioBufferList* abl, uint32_t generation = 3) {
    return rackbridge::bridge::runIoCycle(now, in, inTime, out, abl, 5, generation, st, render, seq);
  }
};

}  // namespace iofix
