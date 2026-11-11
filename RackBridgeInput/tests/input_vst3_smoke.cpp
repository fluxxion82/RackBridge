// VST3 smoke test for RackBridge Input (pattern: RackBridge/tests/vst3_smoke.cpp). Loads the built bundle without its UI,
// checks the contract (one audio effect class, the wrapper's bypass and one parameter "Input" with four steps, one audio
// input and one output bus, no event bus), processes blocks with a constant input and checks the output: the sample itself (10 V per full
// scale, / 10) without a trim, gain x sample + offset over 10 with the trim run_vst3_smoke.sh writes for ES-8 in 1.
//   input_vst3_smoke <bundle> <expected output for an input of 0.25> [<expected for ES-8 in 3>]
// M7 Task 19 (design §9.2, the review's finding 32): with the third argument, the state recalls through the host's
// setState/getState: the v0.1 state (parameters only) and the framed one ("RBIn", version 1, {"inputPort": ...}, the
// parameters, then the wrapper's bypass word) round trip, a framed recall followed by a legacy one clears the port, a
// port the studio does not have plays 0 V, malformed states are refused (state and output unchanged), automation of the
// parameter plays at once (and is ignored while the port is not an es8 input), and every check processes the block
// straight after the recall, with no idle tick.
// Run through run_vst3_smoke.sh (RACKBRIDGE_NO_DEVICE=1 and a temporary RACKBRIDGE_CONFIG_DIR). Nothing pumps the run
// loop: the effect's OnIdle never runs; its constructor read config.json.
#include <CoreFoundation/CoreFoundation.h>
#include "pluginterfaces/base/ipluginbase.h"
#include "pluginterfaces/vst/ivstaudioprocessor.h"
#include "pluginterfaces/vst/ivstcomponent.h"
#include "pluginterfaces/vst/ivsteditcontroller.h"
#include "pluginterfaces/vst/ivstparameterchanges.h"
#include "pluginterfaces/base/ibstream.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <optional>
#include <string>
#include <vector>

using namespace Steinberg;
using namespace Steinberg::Vst;
#define CHECK_HOST(x) do { if (!(x)) { std::fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #x); std::exit(1); } ++checks; } while (0)
static int checks = 0;

static std::string narrow(const String128 s) {
  std::string out;
  for (int i = 0; i < 128 && s[i]; ++i) out += (char)s[i];
  return out;
}


// A host's memory stream (as Steinberg's MemoryStream: reads past the end return what there is).
class MemStream final : public IBStream {
public:
  std::vector<uint8_t> bytes;
  int64 cursor = 0;
  tresult PLUGIN_API queryInterface(const TUID iid, void** obj) override {
    if (FUnknownPrivate::iidEqual(iid, IBStream::iid) || FUnknownPrivate::iidEqual(iid, FUnknown::iid)) { *obj = this; return kResultOk; }
    *obj = nullptr;
    return kNoInterface;
  }
  uint32 PLUGIN_API addRef() override { return 1; }
  uint32 PLUGIN_API release() override { return 1; }
  tresult PLUGIN_API read(void* buffer, int32 n, int32* got) override {
    const int64 left = std::max<int64>(0, int64(bytes.size()) - cursor);
    const int32 k = int32(std::min<int64>(n, left));
    if (k > 0) std::memcpy(buffer, bytes.data() + cursor, size_t(k));
    cursor += k;
    if (got) *got = k;
    return kResultTrue;
  }
  tresult PLUGIN_API write(void* buffer, int32 n, int32* put) override {
    if (cursor + n > int64(bytes.size())) bytes.resize(size_t(cursor + n));
    std::memcpy(bytes.data() + cursor, buffer, size_t(n));
    cursor += n;
    if (put) *put = n;
    return kResultTrue;
  }
  tresult PLUGIN_API seek(int64 pos, int32 mode, int64* result) override {
    const int64 base = mode == kIBSeekSet ? 0 : mode == kIBSeekCur ? cursor : int64(bytes.size());
    cursor = std::max<int64>(0, base + pos);
    if (result) *result = cursor;
    return kResultTrue;
  }
  tresult PLUGIN_API tell(int64* pos) override { if (pos) *pos = cursor; return kResultTrue; }
};

// One parameter change at sample 0 (automation of "Input").
class OneChange final : public IParamValueQueue, public IParameterChanges {
public:
  ParamID id = 0;
  ParamValue value = 0;
  tresult PLUGIN_API queryInterface(const TUID, void** obj) override { *obj = nullptr; return kNoInterface; }
  uint32 PLUGIN_API addRef() override { return 1; }
  uint32 PLUGIN_API release() override { return 1; }
  ParamID PLUGIN_API getParameterId() override { return id; }
  int32 PLUGIN_API getPointCount() override { return 1; }
  tresult PLUGIN_API getPoint(int32 index, int32& offset, ParamValue& v) override {
    if (index != 0) return kResultFalse;
    offset = 0;
    v = value;
    return kResultTrue;
  }
  tresult PLUGIN_API addPoint(int32, ParamValue, int32&) override { return kResultFalse; }
  int32 PLUGIN_API getParameterCount() override { return 1; }
  IParamValueQueue* PLUGIN_API getParameterData(int32 index) override { return index == 0 ? this : nullptr; }
  IParamValueQueue* PLUGIN_API addParameterData(const ParamID&, int32&) override { return nullptr; }
};

// A state as the host stores it: the plug-in's chunk, then the wrapper's bypass word.
static std::vector<uint8_t> legacyState(double input) {
  std::vector<uint8_t> b(sizeof input + 4, 0);
  std::memcpy(b.data(), &input, sizeof input);
  return b;
}
static std::vector<uint8_t> framedState(const std::optional<std::string>& port, double input, uint8_t version = 1) {
  const std::string json = std::string("{\"inputPort\":") + (port ? "\"" + *port + "\"" : std::string("null")) + "}";
  std::vector<uint8_t> b = {'R', 'B', 'I', 'n', version};
  const int32_t len = int32_t(json.size());
  b.insert(b.end(), reinterpret_cast<const uint8_t*>(&len), reinterpret_cast<const uint8_t*>(&len) + 4);
  b.insert(b.end(), json.begin(), json.end());
  b.insert(b.end(), reinterpret_cast<const uint8_t*>(&input), reinterpret_cast<const uint8_t*>(&input) + sizeof input);
  b.insert(b.end(), 4, 0);   // bypass off
  return b;
}

int main(int argc, char** argv) {
  CHECK_HOST(argc == 3 || argc == 4);
  const double expected = std::atof(argv[2]);
  const bool recall = argc == 4;
  const double expectedIn3 = recall ? std::atof(argv[3]) : 0.0;
  const char* noDevice = std::getenv("RACKBRIDGE_NO_DEVICE");
  CHECK_HOST(noDevice && std::strcmp(noDevice, "1") == 0);
  CHECK_HOST(std::getenv("RACKBRIDGE_CONFIG_DIR"));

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
  int effects = 0;
  for (int32 i = 0; i < factory->countClasses(); ++i) {
    PClassInfo info{};
    factory->getClassInfo(i, &info);
    if (!std::strcmp(info.category, kVstAudioEffectClass)) {
      ++effects;
      CHECK_HOST(std::string(info.name) == "RackBridge Input");
      factory->createInstance(info.cid, IComponent::iid, (void**)&component);
    }
  }
  CHECK_HOST(effects == 1);
  CHECK_HOST(component && component->initialize(nullptr) == kResultOk);
  IEditController* controller = nullptr;
  IAudioProcessor* processor = nullptr;
  CHECK_HOST(component->queryInterface(IEditController::iid, (void**)&controller) == kResultOk);
  CHECK_HOST(component->queryInterface(IAudioProcessor::iid, (void**)&processor) == kResultOk);

  // iPlug2's VST3 controller gives an effect a bypass parameter first (IPlugVST3_ControllerBase.h: not an
  // instrument), then the plug-in's own: "Input" with id 0. No MIDI in, so no MIDI CC parameters.
  CHECK_HOST(controller->getParameterCount() == 2);
  int bypass = 0, input = 0;
  for (int32 i = 0; i < 2; ++i) {
    ParameterInfo p{};
    CHECK_HOST(controller->getParameterInfo(i, p) == kResultOk);
    if (p.flags & ParameterInfo::kIsBypass) {
      ++bypass;
      continue;
    }
    ++input;
    CHECK_HOST(p.id == 0);
    CHECK_HOST(narrow(p.title) == "Input");
    CHECK_HOST(p.stepCount == 3);
    CHECK_HOST(p.defaultNormalizedValue == 0.0);   // ES-8 in 1
  }
  CHECK_HOST(bypass == 1 && input == 1);
  CHECK_HOST(component->getBusCount(kAudio, kInput) == 1);
  CHECK_HOST(component->getBusCount(kAudio, kOutput) == 1);
  CHECK_HOST(component->getBusCount(kEvent, kInput) == 0);

  SpeakerArrangement stereo = SpeakerArr::kStereo;
  CHECK_HOST(processor->setBusArrangements(&stereo, 1, &stereo, 1) == kResultOk);
  CHECK_HOST(component->activateBus(kAudio, kInput, 0, true) == kResultOk);
  CHECK_HOST(component->activateBus(kAudio, kOutput, 0, true) == kResultOk);
  constexpr int32 kBlock = 256;
  ProcessSetup setup{kRealtime, kSample32, kBlock, 48000.0};
  CHECK_HOST(processor->setupProcessing(setup) == kResultOk);
  CHECK_HOST(component->setActive(true) == kResultOk && processor->setProcessing(true) == kResultOk);
  std::array<float, kBlock> inL{}, inR{}, outL{}, outR{};
  float* ins[] = {inL.data(), inR.data()};
  float* outs[] = {outL.data(), outR.data()};
  AudioBusBuffers in{}, out{};
  in.numChannels = 2;
  in.channelBuffers32 = ins;
  out.numChannels = 2;
  out.channelBuffers32 = outs;
  // One block of a constant 0.25 (twice: a mono input as Live gives it to a stereo track), optionally with an automation
  // point; every output sample must be `want`.
  const auto play = [&](double want, const OneChange* change) -> bool {
    inL.fill(0.25f);
    inR.fill(0.25f);
    outL.fill(9.f);
    outR.fill(9.f);
    ProcessData data{};
    data.processMode = kRealtime;
    data.symbolicSampleSize = kSample32;
    data.numSamples = kBlock;
    data.numInputs = 1;
    data.inputs = &in;
    data.numOutputs = 1;
    data.outputs = &out;
    data.inputParameterChanges = const_cast<OneChange*>(change);
    if (processor->process(data) != kResultOk) return false;
    for (int s = 0; s < kBlock; ++s) {
      if (std::fabs(outL[s] - want) > 1e-5 || std::fabs(outR[s] - want) > 1e-5) {
        std::fprintf(stderr, "FAIL: output %f / %f, expected %f\n", outL[s], outR[s], want);
        return false;
      }
    }
    return true;
  };
  for (int block = 0; block < 8; ++block)
    CHECK_HOST(play(expected, nullptr));
  if (recall) {
    const auto getState = [&]() {
      MemStream st;
      CHECK_HOST(component->getState(&st) == kResultOk);
      return st.bytes;
    };
    const auto setState = [&](const std::vector<uint8_t>& bytes) {
      MemStream st;
      st.bytes = bytes;
      return component->setState(&st);
    };
    OneChange toIn1, toIn3;
    toIn1.value = 0.0;
    toIn3.value = 2.0 / 3.0;
    // A new instance saves a framed state with no port (the parameter decides).
    CHECK_HOST(getState() == framedState(std::nullopt, 0.0));
    // The v0.1 state (parameters only): ES-8 in 3, played by the very next block; saved back framed, still no port.
    CHECK_HOST(setState(legacyState(2.0)) == kResultOk);
    CHECK_HOST(play(expectedIn3, nullptr));
    CHECK_HOST(getState() == framedState(std::nullopt, 2.0));
    // The framed state round trips.
    CHECK_HOST(setState(framedState(std::string("es8.in1"), 0.0)) == kResultOk);
    CHECK_HOST(play(expected, nullptr));
    CHECK_HOST(getState() == framedState(std::string("es8.in1"), 0.0));
    // Automation plays at once (in the block that carries it) while the port is an es8 input, and the next save
    // carries it although no idle tick folded it.
    CHECK_HOST(play(expectedIn3, &toIn3));
    CHECK_HOST(play(expectedIn3, nullptr));
    CHECK_HOST(getState() == framedState(std::string("es8.in3"), 2.0));
    // A port this studio does not have (config.json's studio is v0.1's: es8, es5): kept, 0 V; automation ignored.
    CHECK_HOST(setState(framedState(std::string("es9.in11"), 2.0)) == kResultOk);
    CHECK_HOST(play(0.0, nullptr));
    CHECK_HOST(play(0.0, &toIn1));
    CHECK_HOST(getState() == framedState(std::string("es9.in11"), 0.0));
    // A legacy recall after a framed one clears the port: the parameter decides again.
    CHECK_HOST(setState(legacyState(2.0)) == kResultOk);
    CHECK_HOST(play(expectedIn3, nullptr));
    const std::vector<uint8_t> before = getState();
    CHECK_HOST(before == framedState(std::nullopt, 2.0));
    // Malformed states are refused: the state, the output and the bypass stay as they were.
    std::vector<uint8_t> nanParam = legacyState(std::nan(""));
    std::vector<uint8_t> longJson = framedState(std::string("es8.in1"), 0.0);
    longJson[5] = 0xff;   // the JSON length past the end
    longJson[6] = 0xff;
    const std::vector<std::vector<uint8_t>> malformed = {framedState(std::string("es8.in1"), 0.0, 2),
                                                         framedState(std::string("es3.out1"), 0.0), nanParam, longJson,
                                                         std::vector<uint8_t>{'R', 'B', 'I', 'n', 0, 0, 0, 0}};   // the magic, then the bypass word
    for (const std::vector<uint8_t>& bad : malformed) {
      setState(bad);   // the wrapper's result is its own; what matters is that nothing changed
      CHECK_HOST(play(expectedIn3, nullptr));
      CHECK_HOST(getState() == before);
    }
  }
  CHECK_HOST(processor->setProcessing(false) == kResultOk && component->setActive(false) == kResultOk);
  CHECK_HOST(component->terminate() == kResultOk);
  component->release();
  CHECK_HOST(leave());
  std::printf("RackBridge Input VST3 smoke: %d checks passed (output %.4f)\n", checks, expected);
  return 0;
}
