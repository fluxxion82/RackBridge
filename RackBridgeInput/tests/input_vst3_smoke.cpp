// VST3 smoke test for RackBridge Input (pattern: RackBridge/tests/vst3_smoke.cpp). Loads the built bundle without its UI,
// checks the contract (one audio effect class, the wrapper's bypass and one parameter "Input" with four steps, one audio
// input and one output bus, no event bus), processes blocks with a constant input and checks the output: the sample itself (10 V per full
// scale, / 10) without a trim, gain x sample + offset over 10 with the trim run_vst3_smoke.sh writes for ES-8 in 1.
//   input_vst3_smoke <bundle> <expected output for an input of 0.25>
// Run through run_vst3_smoke.sh (RACKBRIDGE_NO_DEVICE=1 and a temporary RACKBRIDGE_CONFIG_DIR). Nothing pumps the run
// loop: the effect's OnIdle never runs; its constructor read config.json.
#include <CoreFoundation/CoreFoundation.h>
#include "pluginterfaces/base/ipluginbase.h"
#include "pluginterfaces/vst/ivstaudioprocessor.h"
#include "pluginterfaces/vst/ivstcomponent.h"
#include "pluginterfaces/vst/ivsteditcontroller.h"
#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

using namespace Steinberg;
using namespace Steinberg::Vst;
#define CHECK_HOST(x) do { if (!(x)) { std::fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #x); std::exit(1); } ++checks; } while (0)
static int checks = 0;

static std::string narrow(const String128 s) {
  std::string out;
  for (int i = 0; i < 128 && s[i]; ++i) out += (char)s[i];
  return out;
}

int main(int argc, char** argv) {
  CHECK_HOST(argc == 3);
  const double expected = std::atof(argv[2]);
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
  for (int block = 0; block < 8; ++block) {
    inL.fill(0.25f);
    inR.fill(0.25f);   // a mono input as Live gives it to a stereo track: twice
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
    CHECK_HOST(processor->process(data) == kResultOk);
    for (int s = 0; s < kBlock; ++s) {
      if (std::fabs(outL[s] - expected) > 1e-5 || std::fabs(outR[s] - expected) > 1e-5) {
        std::fprintf(stderr, "FAIL: output %f / %f, expected %f\n", outL[s], outR[s], expected);
        return 1;
      }
    }
  }
  CHECK_HOST(processor->setProcessing(false) == kResultOk && component->setActive(false) == kResultOk);
  CHECK_HOST(component->terminate() == kResultOk);
  component->release();
  CHECK_HOST(leave());
  std::printf("RackBridge Input VST3 smoke: %d checks passed (output %.4f)\n", checks, expected);
  return 0;
}
