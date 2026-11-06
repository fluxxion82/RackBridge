// VST3 host-interface smoke test for RackBridge (pattern: iPlug2/Examples/SynthLedRemote/tests/vst3_smoke.cpp).
// Loads the built bundle without opening its UI, checks the parameter contract (13 own parameters, the union of every role's, plus the wrapper's
// 130 MIDI CC parameters, no bypass) and the buses (an event input bus, which Live requires of an instrument), drives 200 real-time blocks with a playing transport at 120 BPM, then an offline render
// entered and left the way a host does it (setProcessing(false), setActive(false), setupProcessing with the new
// process mode, setActive(true), setProcessing(true): iPlug2 takes the offline flag from the stored ProcessSetup,
// not from ProcessData::processMode) twice, playing and stopped, back to real time each time, asserts silent outputs, round-trips the state (envelope version 2) and loads
// edge-case states (an unknown envelope version, version-1 M1 chunks with two parameter doubles, legacy payloads
// without labelFollowsTrack, a valid envelope with a truncated parameter trailer, a template-format state, random
// bytes), then loads a version-1 Clock set and renders the Voice role with note events (a VST3 event list) and the CV role
// with a parameter set, silent each time. Run through run_vst3_smoke.sh, which sets
// RACKBRIDGE_NO_DEVICE=1 and temporary RACKBRIDGE_CONFIG_DIR / RACKBRIDGE_LOCK_DIR: the bridge never opens or
// enumerates hardware, and its config file and lock stay out of the user's Application Support folder.
// Nothing here pumps the main run loop, so the plug-in's OnIdle (which would request the hardware) never runs.
#include <CoreFoundation/CoreFoundation.h>
#include "pluginterfaces/base/ibstream.h"
#include "pluginterfaces/base/ipluginbase.h"
#include "pluginterfaces/vst/ivstaudioprocessor.h"
#include "pluginterfaces/vst/ivstcomponent.h"
#include "pluginterfaces/vst/ivsteditcontroller.h"
#include "pluginterfaces/vst/ivstevents.h"
#include "pluginterfaces/vst/ivstprocesscontext.h"
#include "pluginterfaces/gui/iplugview.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <string>
#include <thread>
#include <atomic>
#include <chrono>
#include <vector>

using namespace Steinberg;
using namespace Steinberg::Vst;
#define CHECK_HOST(x) do { if (!(x)) { std::fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #x); std::exit(1); } ++checks; } while (0)
static int checks = 0;

// Stack-owned host objects: the plug-in may retain interfaces during this test.
#define HOST_UNKNOWN \
  tresult PLUGIN_API queryInterface(const TUID, void** p) override { *p = nullptr; return kNoInterface; } \
  uint32 PLUGIN_API addRef() override { return 1; } \
  uint32 PLUGIN_API release() override { return 1; }

struct Stream : IBStream {
  HOST_UNKNOWN
  std::vector<uint8> bytes;
  int64 pos = 0;
  tresult PLUGIN_API read(void* dst, int32 n, int32* count = nullptr) override {
    const int32 available = (int32)std::max<int64>(0, std::min<int64>(n, (int64)bytes.size() - pos));
    if (available > 0) std::memcpy(dst, bytes.data() + pos, available);
    pos += available;
    if (count) *count = available;
    return available > 0 ? kResultOk : kResultFalse;
  }
  tresult PLUGIN_API write(void* src, int32 n, int32* count = nullptr) override {
    bytes.resize((size_t)pos + n);
    std::memcpy(bytes.data() + pos, src, n);
    pos += n;
    if (count) *count = n;
    return kResultOk;
  }
  tresult PLUGIN_API seek(int64 offset, int32 mode, int64* result = nullptr) override {
    const int64 next = offset + (mode == kIBSeekCur ? pos : mode == kIBSeekEnd ? (int64)bytes.size() : 0);
    if (next < 0 || next > (int64)bytes.size()) return kResultFalse;
    pos = next;
    if (result) *result = pos;
    return kResultOk;
  }
  tresult PLUGIN_API tell(int64* result) override { *result = pos; return kResultOk; }
};

static Stream stateOf(IComponent* c) {
  Stream s;
  if (c->getState(&s) != kResultOk) { std::fprintf(stderr, "FAIL: getState\n"); std::exit(1); }
  s.pos = 0;
  return s;
}

// A VST3 String128 (UTF-16) narrowed to ASCII: the parameter names are plain ASCII.
static std::string narrow(const String128 s) {
  std::string out;
  for (int i = 0; i < 128 && s[i]; ++i) out += (char)s[i];
  return out;
}

static bool contains(const std::vector<uint8>& bytes, const char* needle) {
  const std::string hay(bytes.begin(), bytes.end());
  return hay.find(needle) != std::string::npos;
}

int main(int argc, char** argv) {
  CHECK_HOST(argc == 2);
  const char* noDevice = std::getenv("RACKBRIDGE_NO_DEVICE");
  CHECK_HOST(noDevice && std::strcmp(noDevice, "1") == 0);   // never open the rack from a test
  CHECK_HOST(std::getenv("RACKBRIDGE_CONFIG_DIR") && std::getenv("RACKBRIDGE_LOCK_DIR"));

  CFURLRef url = CFURLCreateFromFileSystemRepresentation(nullptr, (const UInt8*)argv[1], (CFIndex)std::strlen(argv[1]), true);
  CFBundleRef bundle = CFBundleCreate(nullptr, url);
  CFRelease(url);
  CHECK_HOST(bundle && CFBundleLoadExecutable(bundle));
  auto entry = (bool (*)(CFBundleRef))CFBundleGetFunctionPointerForName(bundle, CFSTR("bundleEntry"));
  auto leave = (bool (*)())CFBundleGetFunctionPointerForName(bundle, CFSTR("bundleExit"));
  auto getFactory = (IPluginFactory * (*)())CFBundleGetFunctionPointerForName(bundle, CFSTR("GetPluginFactory"));
  CHECK_HOST(entry && leave && getFactory && entry(bundle));
  IPluginFactory* factory = getFactory();
  IComponent* component = nullptr;
  for (int32 i = 0; i < factory->countClasses(); ++i) {
    PClassInfo info{};
    factory->getClassInfo(i, &info);
    if (!std::strcmp(info.category, kVstAudioEffectClass))
      factory->createInstance(info.cid, IComponent::iid, (void**)&component);
  }
  CHECK_HOST(component && component->initialize(nullptr) == kResultOk);
  IEditController* controller = nullptr;
  IAudioProcessor* processor = nullptr;
  CHECK_HOST(component->queryInterface(IEditController::iid, (void**)&controller) == kResultOk);
  CHECK_HOST(component->queryInterface(IAudioProcessor::iid, (void**)&processor) == kResultOk);

  // Parameters, the union of every role's (RackBridge-Shared.h): Clock: Rate (enum, default 24 PPQN = index 4),
  // Clock: Pulse width (ms, default 5), Voice: Octave (0), Voice: Fine (0 cents), Voice: Bend range (2 st), CV 1 to
  // CV 8 (0 %), then the 130 MIDI CC
  // parameters the iPlug2 VST3 wrapper adds with PLUG_DOES_MIDI_IN (128 CCs, channel aftertouch, pitch bend; one
  // channel). MIDI in is on because Live refuses an instrument VST3 without an event input bus.
  // kMIDICCParamStartIdx: iPlug2/IPlug/IPlugConstants.h, enum EVST3ParamIDs: kBypassParam = 65536,
  // kPresetParam = 65537, kMIDICCParamStartIdx = 65538.
  constexpr ParamID kMidiCCParamStartIdx = 65538;
  constexpr int32 kOwnParams = 13;
  constexpr int32 kMidiCCParams = 130;
  const int32 paramCount = controller->getParameterCount();
  if (paramCount != kOwnParams + kMidiCCParams)
    std::fprintf(stderr, "parameter count %d (expected %d: 13 own + %d MIDI CC)\n", paramCount, kOwnParams + kMidiCCParams, kMidiCCParams);
  CHECK_HOST(paramCount == kOwnParams + kMidiCCParams);
  const double defaults[] = {4.0, 5.0, 0.0, 0.0, 2.0, 0, 0, 0, 0, 0, 0, 0, 0};
  static_assert(sizeof defaults / sizeof defaults[0] == kOwnParams);
  for (int32 i = 0; i < paramCount; ++i) {
    ParameterInfo info{};
    CHECK_HOST(controller->getParameterInfo(i, info) == kResultOk);
    CHECK_HOST(!(info.flags & ParameterInfo::kIsBypass));
    if (i < kOwnParams) {
      CHECK_HOST(info.id == (ParamID)i);
      CHECK_HOST(std::abs(controller->normalizedParamToPlain(info.id, info.defaultNormalizedValue) - defaults[i]) < 1e-6);
    } else {
      CHECK_HOST(info.id >= kMidiCCParamStartIdx);
    }
  }
  // Names, prefixed by role so Live's parameter chooser reads well.
  {
    const char* names[] = {"Clock: Rate", "Clock: Pulse width", "Voice: Octave", "Voice: Fine", "Voice: Bend range",
                           "CV 1", "CV 2", "CV 3", "CV 4", "CV 5", "CV 6", "CV 7", "CV 8"};
    static_assert(sizeof names / sizeof names[0] == kOwnParams);
    for (int32 i = 0; i < kOwnParams; ++i) {
      ParameterInfo info{};
      CHECK_HOST(controller->getParameterInfo(i, info) == kResultOk);
      if (narrow(info.title) != names[i])
        std::fprintf(stderr, "parameter %d is named \"%s\" (expected \"%s\")\n", i, narrow(info.title).c_str(), names[i]);
      CHECK_HOST(narrow(info.title) == names[i]);
    }
  }

  // Buses: no audio input, one stereo output, one event input (Live needs it on an instrument), no event output.
  CHECK_HOST(component->getBusCount(kAudio, kInput) == 0);
  CHECK_HOST(component->getBusCount(kAudio, kOutput) == 1);
  CHECK_HOST(component->getBusCount(kEvent, kInput) == 1);
  CHECK_HOST(component->getBusCount(kEvent, kOutput) == 0);
  SpeakerArrangement stereo = SpeakerArr::kStereo;
  CHECK_HOST(processor->setBusArrangements(nullptr, 0, &stereo, 1) == kResultOk);
  CHECK_HOST(component->activateBus(kAudio, kOutput, 0, true) == kResultOk);

  constexpr int32 kBlock = 512;
  constexpr double kRate = 48000.0;
  int32 processMode = kRealtime;
  ProcessSetup setup{kRealtime, kSample32, kBlock, kRate};
  CHECK_HOST(processor->setupProcessing(setup) == kResultOk);
  CHECK_HOST(component->setActive(true) == kResultOk && processor->setProcessing(true) == kResultOk);
  // A host changes the process mode only while the plug-in is inactive: stop processing, deactivate, set up,
  // activate, process.
  auto switchMode = [&](int32 mode) {
    CHECK_HOST(processor->setProcessing(false) == kResultOk);
    CHECK_HOST(component->setActive(false) == kResultOk);
    ProcessSetup s{mode, kSample32, kBlock, kRate};
    CHECK_HOST(processor->setupProcessing(s) == kResultOk);
    CHECK_HOST(component->setActive(true) == kResultOk);
    CHECK_HOST(processor->setProcessing(true) == kResultOk);
    processMode = mode;
  };

  std::array<float, kBlock> outLeft{}, outRight{};
  float* outputs[] = {outLeft.data(), outRight.data()};
  AudioBusBuffers out{};
  out.numChannels = 2;
  out.channelBuffers32 = outputs;
  ProcessContext ctx{};
  ctx.state = ProcessContext::kPlaying | ProcessContext::kTempoValid | ProcessContext::kProjectTimeMusicValid;
  ctx.sampleRate = kRate;
  ctx.tempo = 120.0;
  auto runBlock = [&](IEventList* events = nullptr) {
    outLeft.fill(1.f);   // the plug-in must overwrite the outputs with silence
    outRight.fill(-1.f);
    ProcessData data{};
    data.processMode = processMode;   // informational: iPlug2 reads the mode from the stored ProcessSetup
    data.symbolicSampleSize = kSample32;
    data.numSamples = kBlock;
    data.numInputs = 0;
    data.inputs = nullptr;
    data.numOutputs = 1;
    data.outputs = &out;
    data.processContext = &ctx;
    data.inputEvents = events;
    CHECK_HOST(processor->process(data) == kResultOk);
    CHECK_HOST(std::all_of(outLeft.begin(), outLeft.end(), [](float v) { return v == 0.f; }));
    CHECK_HOST(std::all_of(outRight.begin(), outRight.end(), [](float v) { return v == 0.f; }));
    ctx.projectTimeSamples += kBlock;
    ctx.projectTimeMusic += kBlock / kRate * 2.0;   // 120 BPM = 2 beats per second
  };
  for (int block = 0; block < 200; ++block) runBlock();
  // Offline -> real time, Live's export sequence. setActive(false) suspends; setActive(true) never lifts (the
  // offline blocks have not come yet: a lift there would run the clock on the last transport until the first
  // offline block); every offline block re-asserts the suspension; the first real-time block of an activation (or
  // after an offline block) lifts it on the render thread and rechecks that the instance is still active
  // (bridge/include/rackbridge/bridge/suspension_gate.h, unit-tested in bridge/tests/test_suspension_gate.cpp with
  // these sequences). Nothing here can read the bridge's suspension flag, so the lift itself is the Live
  // checklist's (VST3 and AU export items); this runs the render- and main-thread halves of the gate through the
  // real wrapper, and the outputs stay silent throughout.
  switchMode(kOffline);                                           // an export (or Freeze): the instance suspends itself
  for (int block = 0; block < 8; ++block) runBlock();
  switchMode(kRealtime);                                          // and resumes: activation, then the first real-time block
  for (int block = 0; block < 8; ++block) runBlock();
  ctx.state &= ~ProcessContext::kPlaying;                         // transport stopped
  for (int block = 0; block < 8; ++block) runBlock();
  switchMode(kOffline);                                           // a second export, from a stopped transport
  for (int block = 0; block < 4; ++block) runBlock();
  ctx.state |= ProcessContext::kPlaying;                          // playing inside the render
  for (int block = 0; block < 4; ++block) runBlock();
  switchMode(kRealtime);                                          // back to real time while playing
  runBlock();                                                     // the block that lifts the suspension
  for (int block = 0; block < 8; ++block) runBlock();
  ctx.state &= ~ProcessContext::kPlaying;
  for (int block = 0; block < 8; ++block) runBlock();

  // State: u8 version (2), i32 length, the instance JSON, the 13 parameters, then the wrapper's bypass word.
  Stream a = stateOf(component);
  CHECK_HOST(a.bytes.size() > 6 && a.bytes[0] == 2);
  CHECK_HOST(contains(a.bytes, "\"role\":\"clock\""));
  CHECK_HOST(contains(a.bytes, "\"label\":\"Clock\""));
  CHECK_HOST(contains(a.bytes, "\"labelFollowsTrack\":true"));
  CHECK_HOST(component->setState(&a) == kResultOk);
  Stream b = stateOf(component);
  CHECK_HOST(a.bytes == b.bytes);

  auto plainOf = [&](ParamID id) { return controller->normalizedParamToPlain(id, controller->getParamNormalized(id)); };
  auto setPlain = [&](ParamID id, double v) {
    CHECK_HOST(controller->setParamNormalized(id, controller->plainParamToNormalized(id, v)) == kResultOk);
  };

  // Changed parameters survive the round trip: one of M1's (Clock: Pulse width) and one added in v2 (CV 3).
  const double width = 12.5;
  const double cv3 = 37.5;
  setPlain(1, width);
  setPlain(7, cv3);
  Stream changed = stateOf(component);
  CHECK_HOST(changed.bytes != a.bytes && changed.bytes[0] == 2);
  setPlain(1, defaults[1]);
  setPlain(7, defaults[7]);
  CHECK_HOST(component->setState(&changed) == kResultOk);
  CHECK_HOST(std::abs(plainOf(1) - width) < 1e-6);
  CHECK_HOST(std::abs(plainOf(7) - cv3) < 1e-6);
  Stream again = stateOf(component);
  CHECK_HOST(again.bytes == changed.bytes);

  // Garbage and truncated state must not crash (iPlug2 then fails to read the bypass word: kResultFalse is fine),
  // and a good state still loads afterwards.
  Stream garbage;
  const char junk[] = "\x07\xff\xff\xff\x7fnot a RackBridge state";
  garbage.write((void*)junk, (int32)sizeof junk);
  garbage.pos = 0;
  component->setState(&garbage);
  Stream truncated;
  truncated.write(a.bytes.data(), 3);
  truncated.pos = 0;
  component->setState(&truncated);
  a.pos = 0;
  CHECK_HOST(component->setState(&a) == kResultOk);
  Stream restored = stateOf(component);
  CHECK_HOST(restored.bytes == a.bytes);

  // An envelope of an unknown version (3) with a valid length: the payload is skipped, the parameters that are
  // there (all 13) still load.
  {
    // A payload whose label and port differ from the current ones, so a loader that parsed it would show.
    const std::string future =
        "{\"version\":3,\"role\":\"clock\",\"label\":\"Future\",\"clock\":{\"clockPort\":\"es5.gate2\",\"runPort\":null,\"resetPort\":null}}";
    int32 oldLen = 0;
    std::memcpy(&oldLen, changed.bytes.data() + 1, 4);
    Stream v3;
    const uint8 version = 3;
    const int32 len = (int32)future.size();
    v3.write((void*)&version, 1);
    v3.write((void*)&len, 4);
    v3.write((void*)future.data(), len);
    // the 13 doubles (pulse width 12.5, CV 3 37.5) and the bypass word of the changed state
    v3.write((void*)(changed.bytes.data() + 5 + oldLen), (int32)(changed.bytes.size() - 5 - oldLen));
    v3.pos = 0;
    setPlain(1, defaults[1]);
    setPlain(7, defaults[7]);
    CHECK_HOST(component->setState(&v3) == kResultOk);
    CHECK_HOST(std::abs(plainOf(1) - width) < 1e-6);
    CHECK_HOST(std::abs(plainOf(7) - cv3) < 1e-6);
    Stream after = stateOf(component);
    CHECK_HOST(contains(after.bytes, "\"label\":\"Clock\""));   // the instance state was kept, not replaced
    CHECK_HOST(!contains(after.bytes, "Future"));
    CHECK_HOST(!contains(after.bytes, "es5.gate2"));
  }

  // Version-1 chunks (M1 sets): the JSON, then two parameter doubles (rate, pulse width). They load with their
  // payload; the parameters added in v2 take their defaults. Legacy payloads (saved before labelFollowsTrack): true
  // when the label is the default "Clock", false otherwise; an explicit field wins.
  auto envelope = [&](const std::string& payload, std::array<double, 2> rateWidth = {4.0, 5.0}) {
    Stream s;
    const uint8 version = 1;
    const int32 len = (int32)payload.size();
    s.write((void*)&version, 1);
    s.write((void*)&len, 4);
    s.write((void*)payload.data(), len);
    s.write((void*)rateWidth.data(), (int32)sizeof(double) * 2);
    const int32 bypass = 0;
    s.write((void*)&bypass, 4);
    s.pos = 0;
    return s;
  };
  {
    setPlain(2, 3.0);    // Voice: Octave away from its default
    setPlain(1, 20.0);   // and the pulse width away from the chunk's
    Stream drums = envelope("{\"version\":1,\"role\":\"clock\",\"label\":\"Drums\",\"clock\":{\"clockPort\":null,\"runPort\":null,\"resetPort\":null}}");
    CHECK_HOST(component->setState(&drums) == kResultOk);
    CHECK_HOST(std::abs(plainOf(2) - defaults[2]) < 1e-6);   // not in a v1 chunk: back to its default
    CHECK_HOST(std::abs(plainOf(1) - 5.0) < 1e-6);           // the chunk's
    Stream s = stateOf(component);
    CHECK_HOST(s.bytes[0] == 2);                             // the next save writes v2
    CHECK_HOST(contains(s.bytes, "\"label\":\"Drums\""));
    CHECK_HOST(contains(s.bytes, "\"labelFollowsTrack\":false"));
    // A v1 set keeps its ports and its pulse width (M1 loaded the JSON of its own version only).
    setPlain(0, 3.0);   // the rate away from the chunk's
    Stream v1Width = envelope("{\"version\":1,\"role\":\"clock\",\"label\":\"Drums\",\"clock\":{\"clockPort\":\"es5.gate1\",\"runPort\":null,\"resetPort\":null}}", {1.0, 12.5});
    CHECK_HOST(component->setState(&v1Width) == kResultOk);
    CHECK_HOST(std::abs(plainOf(0) - 1.0) < 1e-6);
    CHECK_HOST(std::abs(plainOf(1) - 12.5) < 1e-6);
    s = stateOf(component);
    CHECK_HOST(s.bytes[0] == 2 && contains(s.bytes, "\"clockPort\":\"es5.gate1\""));
    Stream clock = envelope("{\"version\":1,\"role\":\"clock\",\"label\":\"Clock\"}");
    CHECK_HOST(component->setState(&clock) == kResultOk);
    s = stateOf(component);
    CHECK_HOST(contains(s.bytes, "\"labelFollowsTrack\":true"));
    Stream pinned = envelope("{\"version\":1,\"role\":\"clock\",\"label\":\"Clock\",\"labelFollowsTrack\":false}");
    CHECK_HOST(component->setState(&pinned) == kResultOk);
    s = stateOf(component);
    CHECK_HOST(contains(s.bytes, "\"labelFollowsTrack\":false"));
  }

  // A valid envelope followed by a truncated parameter trailer: nothing is committed. The instance state (label,
  // ports, labelFollowsTrack) and the parameters stay as they were, byte for byte.
  {
    a.pos = 0;
    CHECK_HOST(component->setState(&a) == kResultOk);
    const Stream before = stateOf(component);
    const std::string payload =
        "{\"version\":2,\"role\":\"clock\",\"label\":\"Truncated\",\"labelFollowsTrack\":false,"
        "\"clock\":{\"clockPort\":\"es5.gate3\",\"runPort\":\"es5.gate4\",\"resetPort\":null}}";
    // no trailer, half a double, one of 13 doubles, one and a half, 12 of 13, twelve and a half
    for (int keep : {0, 4, 8, 12, 96, 100}) {
      Stream cut;
      const uint8 version = 2;
      const int32 len = (int32)payload.size();
      cut.write((void*)&version, 1);
      cut.write((void*)&len, 4);
      cut.write((void*)payload.data(), len);
      const double params[13] = {0.0, 49.0, 4.0, 100.0, 24.0, 100.0, 100.0, 100.0, 100.0, 100.0, 100.0, 100.0, 100.0};
      cut.write((void*)params, keep);
      cut.pos = 0;
      component->setState(&cut);   // kResultFalse or kResultOk: either way nothing may change
      const Stream after = stateOf(component);
      CHECK_HOST(after.bytes == before.bytes);
      CHECK_HOST(!contains(after.bytes, "Truncated"));
      CHECK_HOST(!contains(after.bytes, "es5.gate3"));
    }
  }

  // The same for a version-1 envelope: its two doubles, cut short (no bypass word), are refused.
  {
    a.pos = 0;
    CHECK_HOST(component->setState(&a) == kResultOk);
    const Stream before = stateOf(component);
    const std::string payload =
        "{\"version\":1,\"role\":\"clock\",\"label\":\"Truncated\",\"clock\":{\"clockPort\":\"es5.gate3\",\"runPort\":null,\"resetPort\":null}}";
    for (int keep : {0, 8, 12}) {
      Stream cut;
      const uint8 version = 1;
      const int32 len = (int32)payload.size();
      cut.write((void*)&version, 1);
      cut.write((void*)&len, 4);
      cut.write((void*)payload.data(), len);
      const double params[2] = {1.0, 12.5};
      cut.write((void*)params, keep);
      cut.pos = 0;
      component->setState(&cut);
      const Stream after = stateOf(component);
      CHECK_HOST(after.bytes == before.bytes);
      CHECK_HOST(!contains(after.bytes, "Truncated"));
      CHECK_HOST(!contains(after.bytes, "es5.gate3"));
    }
  }

  // A non-finite parameter double is refused whole: IParam::Set's clip lets NaN through, and the render thread
  // reads these parameters as integers.
  {
    a.pos = 0;
    CHECK_HOST(component->setState(&a) == kResultOk);
    const Stream before = stateOf(component);
    const std::string payload =
        "{\"version\":2,\"role\":\"clock\",\"label\":\"NonFinite\",\"clock\":{\"clockPort\":\"es5.gate3\",\"runPort\":null,\"resetPort\":null}}";
    for (double bad : {std::numeric_limits<double>::quiet_NaN(), std::numeric_limits<double>::infinity()}) {
      Stream s;
      const uint8 version = 2;
      const int32 len = (int32)payload.size();
      s.write((void*)&version, 1);
      s.write((void*)&len, 4);
      s.write((void*)payload.data(), len);
      double params[13] = {4.0, 5.0, 0.0, 0.0, 2.0, 0, 0, 0, 0, 0, 0, 0, 0};
      std::memcpy(&params[2], &bad, sizeof bad);   // Voice: Octave
      s.write((void*)params, (int32)sizeof params);
      const int32 bypass = 0;
      s.write((void*)&bypass, 4);
      s.pos = 0;
      component->setState(&s);
      const Stream after = stateOf(component);
      CHECK_HOST(after.bytes == before.bytes);
      CHECK_HOST(!contains(after.bytes, "NonFinite"));
    }
  }

  // Not a RackBridge state: the template's format (iPlug2's plain parameter doubles, here one, plus the bypass
  // word) and random bytes. Neither may crash, and both leave the current (default) state and parameters alone.
  auto expectDefaults = [&]() {
    Stream s = stateOf(component);
    CHECK_HOST(s.bytes == a.bytes);
  };
  a.pos = 0;
  CHECK_HOST(component->setState(&a) == kResultOk);
  {
    Stream tmpl;
    const double gain = 50.0;
    const int32 bypass = 0;
    tmpl.write((void*)&gain, 8);
    tmpl.write((void*)&bypass, 4);
    tmpl.pos = 0;
    component->setState(&tmpl);
    expectDefaults();
    uint32 seed = 0x2545F491u;
    for (int round = 0; round < 16; ++round) {
      Stream noise;
      for (int i = 0; i < 64 + 13 * round; ++i) {
        seed = seed * 1664525u + 1013904223u;
        const uint8 byte = uint8(seed >> 24);
        noise.write((void*)&byte, 1);
      }
      noise.pos = 0;
      component->setState(&noise);
      expectDefaults();
    }
  }

  // The roles' render paths. A version-1 set (M1: the two doubles, the M1 JSON) keeps its label and ports and saves
  // as version 2; the parameters added in v2 read their defaults.
  {
    setPlain(2, -2.0);   // Voice: Octave away from its default
    Stream v1 = envelope("{\"version\":1,\"role\":\"clock\",\"label\":\"Clock A\",\"clock\":{\"clockPort\":\"es5.gate1\",\"runPort\":null,\"resetPort\":null}}");
    CHECK_HOST(component->setState(&v1) == kResultOk);
    const Stream s = stateOf(component);
    CHECK_HOST(s.bytes[0] == 2);
    CHECK_HOST(contains(s.bytes, "\"label\":\"Clock A\""));
    CHECK_HOST(contains(s.bytes, "\"clockPort\":\"es5.gate1\""));
    CHECK_HOST(std::abs(plainOf(2) - defaults[2]) < 1e-6);
  }
  // Version-2 envelopes: the payload, the 13 defaults, the wrapper's bypass word.
  auto envelope2 = [&](const std::string& payload) {
    Stream s;
    const uint8 version = 2;
    const int32 len = (int32)payload.size();
    s.write((void*)&version, 1);
    s.write((void*)&len, 4);
    s.write((void*)payload.data(), len);
    s.write((void*)defaults, (int32)sizeof defaults);
    const int32 bypass = 0;
    s.write((void*)&bypass, 4);
    s.pos = 0;
    return s;
  };
  // The Voice role with MIDI in: a note on (channel 0, note 72, velocity 100) at offset 10 and its note off at 300 in
  // every block, through the VST3 event list (iPlug2 hands them to ProcessMidiMsg, which feeds the MIDI ring). With
  // RACKBRIDGE_NO_DEVICE=1 the generation is 0, so the producers push nothing: the outputs stay silent.
  struct NoteEvents : IEventList {
    HOST_UNKNOWN
    int32 PLUGIN_API getEventCount() override { return 2; }
    tresult PLUGIN_API getEvent(int32 index, Event& e) override {
      if (index < 0 || index > 1) return kResultFalse;
      e = Event{};
      e.busIndex = 0;
      e.ppqPosition = 0;
      e.flags = 0;
      if (index == 0) {
        e.sampleOffset = 10;
        e.type = Event::kNoteOnEvent;
        e.noteOn.channel = 0;
        e.noteOn.pitch = 72;
        e.noteOn.velocity = 100.f / 127.f;
        e.noteOn.noteId = -1;
      } else {
        e.sampleOffset = 300;
        e.type = Event::kNoteOffEvent;
        e.noteOff.channel = 0;
        e.noteOff.pitch = 72;
        e.noteOff.velocity = 0.f;
        e.noteOff.noteId = -1;
      }
      return kResultOk;
    }
    tresult PLUGIN_API addEvent(Event&) override { return kResultFalse; }
  } notes;
  {
    Stream voice = envelope2(
        "{\"version\":2,\"role\":\"voice\",\"label\":\"Keys\",\"voice\":{\"voices\":1,\"mode\":\"mono\",\"slots\":"
        "[{\"pitchPort\":\"es8.out1\",\"gatePort\":\"es5.gate1\",\"table\":\"\"}],\"velocityPort\":\"es8.out2\"}}");
    CHECK_HOST(component->setState(&voice) == kResultOk);
    const Stream s = stateOf(component);
    CHECK_HOST(contains(s.bytes, "\"role\":\"voice\""));
    CHECK_HOST(contains(s.bytes, "\"pitchPort\":\"es8.out1\""));
    ctx.state |= ProcessContext::kPlaying;
    for (int block = 0; block < 8; ++block) runBlock(&notes);
  }
  // M5: a Voice with an Aux port, a synced triangle LFO and a Gate envelope, routed onto the pitch and the Aux output;
  // the state keeps all of it (additive keys, version 2) and the blocks render with the transport playing.
  {
    Stream mod = envelope2(
        "{\"version\":2,\"role\":\"voice\",\"label\":\"Lead\",\"voice\":{\"voices\":1,\"mode\":\"mono\",\"slots\":"
        "[{\"pitchPort\":\"es8.out1\",\"gatePort\":\"es5.gate1\",\"table\":\"\",\"auxPort\":\"es8.out3\"}],"
        "\"routes\":[{\"id\":1,\"source\":\"lfo1\",\"dest\":\"pitch\",\"index\":0,\"amount\":0.02},"
        "{\"id\":2,\"source\":\"env1\",\"dest\":\"aux\",\"index\":1}],"
        "\"mod\":{\"lfo\":[{\"shape\":\"triangle\",\"rateMode\":\"sync\",\"division\":\"1/8\"}],"
        "\"env\":[{\"trigger\":\"gate\",\"attackMs\":5,\"sustain\":40}]}}}");
    CHECK_HOST(component->setState(&mod) == kResultOk);
    const Stream s = stateOf(component);
    CHECK_HOST(contains(s.bytes, "\"auxPort\":\"es8.out3\""));
    CHECK_HOST(contains(s.bytes, "\"source\":\"lfo1\""));
    CHECK_HOST(contains(s.bytes, "\"dest\":\"aux\""));
    CHECK_HOST(contains(s.bytes, "\"shape\":\"triangle\""));
    CHECK_HOST(contains(s.bytes, "\"trigger\":\"gate\""));
    CHECK_HOST(contains(s.bytes, "\"sustain\":40.0"));
    for (int block = 0; block < 8; ++block) runBlock(&notes);
  }
  // The CV role: CV 1 on es8.out3 at 75 %.
  {
    Stream cv = envelope2(
        "{\"version\":2,\"role\":\"cv\",\"label\":\"Mod\",\"cv\":{\"slots\":[{\"port\":\"es8.out3\",\"range\":\"0to5\",\"slewMs\":5}]}}");
    CHECK_HOST(component->setState(&cv) == kResultOk);
    const Stream s = stateOf(component);
    CHECK_HOST(contains(s.bytes, "\"role\":\"cv\""));
    CHECK_HOST(contains(s.bytes, "\"port\":\"es8.out3\""));
    setPlain(5, 75.0);   // CV 1
    CHECK_HOST(std::abs(plainOf(5) - 75.0) < 1e-6);
    for (int block = 0; block < 8; ++block) runBlock();
    ctx.state &= ~ProcessContext::kPlaying;
  }

  // Fix H3 (the Live checklist, E18 step 4): the editor's size is kept with the set. iPlug2's VST3 view reports
  // GetEditorWidth/Height from getSize, which the host calls before it attaches the view, so a restored size must be
  // in place right after setState. No view is attached here (no window): a load while an editor is open does not
  // resize it (the loaded size is the next open's), which only the Live checklist sees.
  {
    auto sizeOf = [](IPlugView* v) {
      ViewRect r{};
      CHECK_HOST(v->getSize(&r) == kResultOk);
      return std::make_pair(r.getWidth(), r.getHeight());
    };
    auto resize = [](IPlugView* v, int32 w, int32 h) {
      ViewRect r(0, 0, w, h);
      CHECK_HOST(v->onSize(&r) == kResultOk);
    };
    auto sizeIn = [](const Stream& s) {   // "editorSize":[w,h] in a state's JSON; {-1, -1} when missing
      const std::string hay(s.bytes.begin(), s.bytes.end());
      const auto at = hay.find("\"editorSize\":[");
      if (at == std::string::npos) return std::make_pair(-1, -1);
      int w = -1, h = -1;
      if (std::sscanf(hay.c_str() + at + 14, "%d,%d", &w, &h) != 2) return std::make_pair(-1, -1);
      return std::make_pair(w, h);
    };
    const auto deflt = std::make_pair(600, 560);
    IPlugView* view = controller->createView(ViewType::kEditor);
    CHECK_HOST(view != nullptr);
    CHECK_HOST(sizeOf(view) == deflt);
    CHECK_HOST(sizeIn(stateOf(component)) == deflt);   // every state carries it
    resize(view, 520, 421);
    CHECK_HOST(sizeOf(view) == std::make_pair(520, 421));
    Stream sized = stateOf(component);
    CHECK_HOST(sizeIn(sized) == std::make_pair(520, 421));

    // Below the minimum, past the maximum (config.h: 420 x 320 to 4096 x 4096): clamped, and checkSizeConstraint tells
    // the host the same size the view keeps.
    ViewRect small(0, 0, 300, 200);
    CHECK_HOST(view->checkSizeConstraint(&small) == kResultOk);
    CHECK_HOST(small.getWidth() == 420 && small.getHeight() == 320);
    resize(view, 300, 200);
    CHECK_HOST(sizeOf(view) == std::make_pair(420, 320));
    CHECK_HOST(sizeIn(stateOf(component)) == std::make_pair(420, 320));
    resize(view, 9000, 5000);
    CHECK_HOST(sizeOf(view) == std::make_pair(4096, 4096));

    // A fresh instance given the sized state reports its size before any attach.
    IComponent* fresh = nullptr;
    for (int32 i = 0; i < factory->countClasses(); ++i) {
      PClassInfo info{};
      factory->getClassInfo(i, &info);
      if (!std::strcmp(info.category, kVstAudioEffectClass))
        factory->createInstance(info.cid, IComponent::iid, (void**)&fresh);
    }
    CHECK_HOST(fresh && fresh->initialize(nullptr) == kResultOk);
    IEditController* freshController = nullptr;
    CHECK_HOST(fresh->queryInterface(IEditController::iid, (void**)&freshController) == kResultOk);
    IPlugView* freshView = freshController->createView(ViewType::kEditor);
    CHECK_HOST(freshView != nullptr);
    CHECK_HOST(sizeOf(freshView) == deflt);
    sized.pos = 0;
    CHECK_HOST(fresh->setState(&sized) == kResultOk);
    CHECK_HOST(sizeOf(freshView) == std::make_pair(520, 421));
    CHECK_HOST(sizeIn(stateOf(fresh)) == std::make_pair(520, 421));

    // A rejected or truncated state leaves the size as it was.
    Stream junkState;
    junkState.write((void*)junk, (int32)sizeof junk);
    junkState.pos = 0;
    fresh->setState(&junkState);
    CHECK_HOST(sizeOf(freshView) == std::make_pair(520, 421));
    Stream cut;
    cut.write(sized.bytes.data(), (int32)sized.bytes.size() - 20);   // the parameter trailer cut short
    cut.pos = 0;
    fresh->setState(&cut);
    CHECK_HOST(sizeOf(freshView) == std::make_pair(520, 421));
    CHECK_HOST(sizeIn(stateOf(fresh)) == std::make_pair(520, 421));
    Stream badPayload = envelope2("{\"version\":2,\"role\":\"cv\",\"editorSize\":[700,700]");   // not JSON: refused
    fresh->setState(&badPayload);   // the instance state refused, the parameters loaded: the size stays
    CHECK_HOST(sizeOf(freshView) == std::make_pair(520, 421));

    // A legacy state (no key) and junk sizes give the default.
    Stream legacy = envelope2("{\"version\":2,\"role\":\"cv\",\"label\":\"Mod\"}");
    CHECK_HOST(fresh->setState(&legacy) == kResultOk);
    CHECK_HOST(sizeOf(freshView) == deflt);
    for (const char* junkSize : {"[-520,421]", "[520,99999]", "[\"520\",\"421\"]", "[520]", "null", "[300,200]", "[520.5,421]"}) {
      sized.pos = 0;
      CHECK_HOST(fresh->setState(&sized) == kResultOk);
      CHECK_HOST(sizeOf(freshView) == std::make_pair(520, 421));
      Stream bad = envelope2(std::string("{\"version\":2,\"role\":\"cv\",\"label\":\"Mod\",\"editorSize\":") + junkSize + "}");
      CHECK_HOST(fresh->setState(&bad) == kResultOk);
      if (sizeOf(freshView) != deflt) std::fprintf(stderr, "editorSize %s kept a size\n", junkSize);
      CHECK_HOST(sizeOf(freshView) == deflt);
    }

    // Resizes on this (main) thread while another thread saves: every saved pair is one that was set (h = w - 40).
    resize(view, 600, 560);
    std::atomic<bool> stop{false};
    std::atomic<int> torn{0}, saves{0};
    std::atomic<int> failedSaves{0};
    std::thread saver([&] {
      while (!stop.load()) {
        Stream s;
        if (component->getState(&s) != kResultOk) { ++failedSaves; continue; }
        const auto wh = sizeIn(s);
        if (wh.second != wh.first - 40) ++torn;
        ++saves;
      }
    });
    // At least 20000 resizes and 200 saves, but never past 10 s (a getState that keeps failing would never count a save).
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
    for (int i = 0; (i < 20000 || saves.load() < 200) && std::chrono::steady_clock::now() < deadline; ++i)
      resize(view, 460 + i % 1000, 420 + i % 1000);
    stop.store(true);
    saver.join();
    if (torn.load() != 0) std::fprintf(stderr, "%d of %d saves paired sizes that were never set\n", torn.load(), saves.load());
    CHECK_HOST(torn.load() == 0);
    CHECK_HOST(failedSaves.load() == 0 && saves.load() >= 200);

    resize(view, 600, 560);
    freshView->release();
    freshController->release();
    CHECK_HOST(fresh->terminate() == kResultOk);
    fresh->release();
    view->release();
  }

  runBlock();   // still renders silence after the state loads

  CHECK_HOST(processor->setProcessing(false) == kResultOk);
  CHECK_HOST(component->setActive(false) == kResultOk);
  processor->release();
  controller->release();
  CHECK_HOST(component->terminate() == kResultOk);
  component->release();
  factory->release();
  CHECK_HOST(leave());
  CFRelease(bundle);
  std::printf("RackBridge VST3 smoke: %d checks passed\nOK\n", checks);
  return 0;
}
