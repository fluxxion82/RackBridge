// RackBridge Input's AU state recall host (M7 Task 19, design §9.2, the review's finding 32 and round 2). Opens the AUv2
// effect, renders blocks of a constant 0.25 and checks the output while the state is recalled through
// kAudioUnitProperty_ClassInfo: the v0.1 state (parameters only) and the framed one ("RBIn", version 1,
// {"inputPort": ...}, the parameters) round trip, a framed recall followed by a legacy one clears the port, a port the
// studio does not have plays 0 V, malformed states are refused (the property set fails, state and output unchanged),
// AudioUnitSetParameter plays at once (and is ignored while the port is not an es8 input), every recall is followed by a
// render straight away (no idle tick), and finally a framed recall set from a background thread while the main thread
// runs the plug-in's idle poll and a third thread renders: every block is one snapshot's (constant, one of the values
// the states give), and the last recall plays in the first block rendered after it.
//   input_au_recall <expected ES-8 in 1> <expected ES-8 in 3> [<RackBridgeInput.component>]
// Without the bundle argument it opens the installed component (aufx RBIn Ster: check.sh --plugin section 5b, after
// auval); with it, it loads that bundle and registers its factory in this process only (nothing installed).
// Run through run_au_recall.sh (RACKBRIDGE_NO_DEVICE=1, a temporary RACKBRIDGE_CONFIG_DIR with trims for ES-8 in 1 and 3).
#import <AudioToolbox/AudioToolbox.h>
#import <CoreFoundation/CoreFoundation.h>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <optional>
#include <string>
#include <thread>
#include <vector>

#define CHECK_HOST(x) do { if (!(x)) { std::fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #x); std::exit(1); } ++checks; } while (0)
static int checks = 0;

namespace {

constexpr UInt32 kBlock = 256;
constexpr double kRate = 48000.0;
AudioUnit au = nullptr;

OSStatus constantInput(void*, AudioUnitRenderActionFlags*, const AudioTimeStamp*, UInt32, UInt32 frames, AudioBufferList* io)
{
  for (UInt32 b = 0; b < io->mNumberBuffers; ++b)
  {
    float* p = static_cast<float*>(io->mBuffers[b].mData);
    for (UInt32 i = 0; i < frames; ++i)
      p[i] = 0.25f;
  }
  return noErr;
}

// One block; the output's value when every sample of both channels is the same, else NaN.
double render(double sampleTime)
{
  std::vector<float> l(kBlock, 9.f), r(kBlock, 9.f);
  struct { AudioBufferList list; AudioBuffer second; } buffers;
  buffers.list.mNumberBuffers = 2;
  buffers.list.mBuffers[0] = AudioBuffer{1, kBlock * sizeof(float), l.data()};
  buffers.second = AudioBuffer{1, kBlock * sizeof(float), r.data()};
  AudioTimeStamp ts{};
  ts.mSampleTime = sampleTime;
  ts.mFlags = kAudioTimeStampSampleTimeValid;
  AudioUnitRenderActionFlags flags = 0;
  if (AudioUnitRender(au, &flags, &ts, 0, kBlock, &buffers.list) != noErr)
    return NAN;
  for (UInt32 i = 0; i < kBlock; ++i)
    if (l[i] != l[0] || r[i] != l[0])
      return NAN;
  return l[0];
}
bool near(double a, double b) { return std::fabs(a - b) < 1e-5; }

std::vector<uint8_t> legacyState(double input)
{
  std::vector<uint8_t> b(sizeof input);
  std::memcpy(b.data(), &input, sizeof input);
  return b;
}
std::vector<uint8_t> framedState(const std::optional<std::string>& port, double input, uint8_t version = 1)
{
  const std::string json = std::string("{\"inputPort\":") + (port ? "\"" + *port + "\"" : std::string("null")) + "}";
  std::vector<uint8_t> b = {'R', 'B', 'I', 'n', version};
  const int32_t len = int32_t(json.size());
  b.insert(b.end(), reinterpret_cast<const uint8_t*>(&len), reinterpret_cast<const uint8_t*>(&len) + 4);
  b.insert(b.end(), json.begin(), json.end());
  b.insert(b.end(), reinterpret_cast<const uint8_t*>(&input), reinterpret_cast<const uint8_t*>(&input) + sizeof input);
  return b;
}

// The plug-in's state as the host saves it (ClassInfo's "data").
std::vector<uint8_t> getState()
{
  CFPropertyListRef plist = nullptr;
  UInt32 size = sizeof plist;
  if (AudioUnitGetProperty(au, kAudioUnitProperty_ClassInfo, kAudioUnitScope_Global, 0, &plist, &size) != noErr || !plist)
    return {};
  std::vector<uint8_t> out;
  if (CFDataRef data = (CFDataRef) CFDictionaryGetValue((CFDictionaryRef) plist, CFSTR(kAUPresetDataKey)))
    out.assign(CFDataGetBytePtr(data), CFDataGetBytePtr(data) + CFDataGetLength(data));
  CFRelease(plist);
  return out;
}
// ClassInfo as the host recalls it: the dictionary the plug-in gave, with `bytes` as its data.
OSStatus setState(const std::vector<uint8_t>& bytes)
{
  CFPropertyListRef plist = nullptr;
  UInt32 size = sizeof plist;
  if (AudioUnitGetProperty(au, kAudioUnitProperty_ClassInfo, kAudioUnitScope_Global, 0, &plist, &size) != noErr || !plist)
    return -1;
  CFMutableDictionaryRef dict = CFDictionaryCreateMutableCopy(nullptr, 0, (CFDictionaryRef) plist);
  CFRelease(plist);
  CFDataRef data = CFDataCreate(nullptr, bytes.data(), CFIndex(bytes.size()));
  CFDictionarySetValue(dict, CFSTR(kAUPresetDataKey), data);
  CFRelease(data);
  CFPropertyListRef in = dict;
  const OSStatus st = AudioUnitSetProperty(au, kAudioUnitProperty_ClassInfo, kAudioUnitScope_Global, 0, &in, sizeof in);
  CFRelease(dict);
  return st;
}

}  // namespace

int main(int argc, char** argv)
{
  CHECK_HOST(argc == 3 || argc == 4);
  const double in1 = std::atof(argv[1]), in3 = std::atof(argv[2]);
  const char* noDevice = std::getenv("RACKBRIDGE_NO_DEVICE");
  CHECK_HOST(noDevice && std::strcmp(noDevice, "1") == 0);
  CHECK_HOST(std::getenv("RACKBRIDGE_CONFIG_DIR"));

  AudioComponentDescription desc{kAudioUnitType_Effect, 'RBIn', 'Ster', 0, 0};
  AudioComponent comp = nullptr;
  if (argc == 4)
  {
    // A bundle built elsewhere: its factory registered in this process only, under a subtype of its own (the
    // installed component, if any, is not touched). The plug-in's ClassInfo keeps its own ids.
    CFURLRef url = CFURLCreateFromFileSystemRepresentation(nullptr, (const UInt8*) argv[3], (CFIndex) std::strlen(argv[3]), true);
    CFBundleRef bundle = CFBundleCreate(nullptr, url);
    CFRelease(url);
    CHECK_HOST(bundle && CFBundleLoadExecutable(bundle));
    auto factory = (AudioComponentFactoryFunction) CFBundleGetFunctionPointerForName(bundle, CFSTR("RackBridgeInput_Factory"));
    CHECK_HOST(factory);
    AudioComponentDescription local = desc;
    local.componentSubType = 'RBIt';
    comp = AudioComponentRegister(&local, CFSTR("SterlingAlbury: RackBridge Input (recall test)"), 0x00010000, factory);
  }
  else
    comp = AudioComponentFindNext(nullptr, &desc);
  CHECK_HOST(comp);
  CHECK_HOST(AudioComponentInstanceNew(comp, &au) == noErr && au);

  AudioStreamBasicDescription fmt{};
  fmt.mSampleRate = kRate;
  fmt.mFormatID = kAudioFormatLinearPCM;
  fmt.mFormatFlags = kAudioFormatFlagsNativeFloatPacked | kAudioFormatFlagIsNonInterleaved;
  fmt.mBytesPerPacket = fmt.mBytesPerFrame = sizeof(float);
  fmt.mFramesPerPacket = 1;
  fmt.mChannelsPerFrame = 2;
  fmt.mBitsPerChannel = 32;
  CHECK_HOST(AudioUnitSetProperty(au, kAudioUnitProperty_StreamFormat, kAudioUnitScope_Input, 0, &fmt, sizeof fmt) == noErr);
  CHECK_HOST(AudioUnitSetProperty(au, kAudioUnitProperty_StreamFormat, kAudioUnitScope_Output, 0, &fmt, sizeof fmt) == noErr);
  UInt32 maxFrames = 1024;
  CHECK_HOST(AudioUnitSetProperty(au, kAudioUnitProperty_MaximumFramesPerSlice, kAudioUnitScope_Global, 0, &maxFrames, sizeof maxFrames) == noErr);
  AURenderCallbackStruct cb{constantInput, nullptr};
  CHECK_HOST(AudioUnitSetProperty(au, kAudioUnitProperty_SetRenderCallback, kAudioUnitScope_Input, 0, &cb, sizeof cb) == noErr);
  CHECK_HOST(AudioUnitInitialize(au) == noErr);

  double t = 0;
  const auto play = [&](double want) {
    const double v = render(t);
    t += kBlock;
    if (!near(v, want))
      std::fprintf(stderr, "output %f, expected %f\n", v, want);
    return near(v, want);
  };
  CHECK_HOST(play(in1));
  CHECK_HOST(getState() == framedState(std::nullopt, 0.0));
  // The v0.1 state: ES-8 in 3 in the very next block; saved back framed with no port.
  CHECK_HOST(setState(legacyState(2.0)) == noErr);
  CHECK_HOST(play(in3));
  CHECK_HOST(getState() == framedState(std::nullopt, 2.0));
  // The framed state round trips.
  CHECK_HOST(setState(framedState(std::string("es8.in1"), 0.0)) == noErr);
  CHECK_HOST(play(in1));
  CHECK_HOST(getState() == framedState(std::string("es8.in1"), 0.0));
  // Automation plays at once while the port is an es8 input; the save carries it although no idle tick folded it.
  CHECK_HOST(AudioUnitSetParameter(au, 0, kAudioUnitScope_Global, 0, 2.0f, 0) == noErr);
  CHECK_HOST(play(in3));
  CHECK_HOST(getState() == framedState(std::string("es8.in3"), 2.0));
  // A port the studio does not have: kept, 0 V; automation ignored.
  CHECK_HOST(setState(framedState(std::string("es9.in11"), 2.0)) == noErr);
  CHECK_HOST(play(0.0));
  CHECK_HOST(AudioUnitSetParameter(au, 0, kAudioUnitScope_Global, 0, 0.0f, 0) == noErr);
  CHECK_HOST(play(0.0));
  // A legacy recall after a framed one clears the port.
  CHECK_HOST(setState(legacyState(2.0)) == noErr);
  CHECK_HOST(play(in3));
  const std::vector<uint8_t> before = getState();
  CHECK_HOST(before == framedState(std::nullopt, 2.0));
  // Malformed states are refused: the property set fails, nothing changes.
  std::vector<uint8_t> longJson = framedState(std::string("es8.in1"), 0.0);
  longJson[5] = 0xff;
  longJson[6] = 0xff;
  const std::vector<std::vector<uint8_t>> malformed = {framedState(std::string("es8.in1"), 0.0, 2),
                                                       framedState(std::string("es3.out1"), 0.0), legacyState(std::nan("")),
                                                       longJson, std::vector<uint8_t>{'R', 'B', 'I', 'n'}};
  for (const std::vector<uint8_t>& bad : malformed)
  {
    CHECK_HOST(setState(bad) != noErr);
    CHECK_HOST(play(in3));
    CHECK_HOST(getState() == before);
  }

  // Round 2: a third thread renders, a background thread recalls framed states, another sets the parameter, and main
  // runs the run loop (the plug-in's idle timer: the config poll and the reconciliation).
  std::atomic<bool> stop{false};
  std::atomic<long> blocks{0}, bad{0};
  std::thread renderer([&] {
    double rt = 1e6;
    while (!stop.load())
    {
      const double v = render(rt);
      rt += kBlock;
      ++blocks;
      if (!(near(v, in1) || near(v, in3) || near(v, 0.25) || near(v, 0.0)))   // one snapshot per block, a known one
        ++bad;
    }
  });
  std::atomic<long> recalls{0};
  std::thread recaller([&] {
    const std::vector<std::vector<uint8_t>> states = {framedState(std::string("es8.in1"), 0.0),
                                                      framedState(std::string("es9.in11"), 1.0), legacyState(2.0),
                                                      framedState(std::string("es8.in4"), 3.0)};
    for (int i = 0; i < 400 && !stop.load(); ++i)
    {
      if (setState(states[size_t(i) % states.size()]) == noErr)
        ++recalls;
      std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
  });
  std::thread automation([&] {
    for (int i = 0; !stop.load(); ++i)
    {
      AudioUnitSetParameter(au, 0, kAudioUnitScope_Global, 0, float(i % 4), 0);
      std::this_thread::sleep_for(std::chrono::microseconds(500));
    }
  });
  const auto deadline = CFAbsoluteTimeGetCurrent() + 3.0;
  while (CFAbsoluteTimeGetCurrent() < deadline)
    CFRunLoopRunInMode(kCFRunLoopDefaultMode, 0.05, false);
  recaller.join();
  stop.store(true);
  automation.join();
  renderer.join();
  CHECK_HOST(bad.load() == 0);
  CHECK_HOST(recalls.load() == 400);
  CHECK_HOST(blocks.load() > 100);
  // The last recall, from a background thread, then a render before any idle tick: the recalled port.
  std::thread last([&] { CHECK_HOST(setState(framedState(std::string("es8.in1"), 0.0)) == noErr); });
  last.join();
  CHECK_HOST(play(in1));

  CHECK_HOST(AudioUnitUninitialize(au) == noErr);
  CHECK_HOST(AudioComponentInstanceDispose(au) == noErr);
  std::printf("RackBridge Input AU recall: %d checks passed (%ld blocks under concurrent recalls)\n", checks, blocks.load());
  return 0;
}
