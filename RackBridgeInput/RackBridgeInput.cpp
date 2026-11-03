#include "RackBridgeInput.h"
#include "IPlug_include_in_plug_src.h"
#include "IControls.h"

#include <CoreAudio/CoreAudio.h>
#include <sys/stat.h>

#include <cstdlib>
#include <fstream>
#include <sstream>
#include <thread>
#include <vector>

using rackbridge::input::BlockFacts;

namespace {

constexpr auto kConfigPoll = std::chrono::seconds(1);
constexpr auto kHold = std::chrono::milliseconds(1000);   // a warning stays up this long after its last block
constexpr auto kPeakHold = std::chrono::milliseconds(300);

bool envFlagSet(const char* name)
{
  const char* v = std::getenv(name);
  return v && *v && std::string(v) != "0";
}

std::string cfString(CFStringRef s)
{
  if (!s)
    return {};
  char buf[512];
  return CFStringGetCString(s, buf, sizeof buf, kCFStringEncodingUTF8) ? std::string(buf) : std::string();
}

// The UID of the output device the bridge would open for `configured` (its name rule: input_effect_core.h
// matchDevice). Property reads only: the device is never opened. "" when none matches.
std::string deviceUidFor(const std::string& configured)
{
  AudioObjectPropertyAddress addr{kAudioHardwarePropertyDevices, kAudioObjectPropertyScopeGlobal,
                                  kAudioObjectPropertyElementMain};
  UInt32 size = 0;
  if (AudioObjectGetPropertyDataSize(kAudioObjectSystemObject, &addr, 0, nullptr, &size) != noErr || size == 0)
    return {};
  std::vector<AudioDeviceID> ids(size / sizeof(AudioDeviceID));
  if (AudioObjectGetPropertyData(kAudioObjectSystemObject, &addr, 0, nullptr, &size, ids.data()) != noErr)
    return {};
  std::vector<std::string> names, uids;
  for (const AudioDeviceID id : ids)
  {
    AudioObjectPropertyAddress streams{kAudioDevicePropertyStreams, kAudioObjectPropertyScopeOutput,
                                       kAudioObjectPropertyElementMain};
    UInt32 n = 0;
    if (AudioObjectGetPropertyDataSize(id, &streams, 0, nullptr, &n) != noErr || n == 0)
      continue;   // the bridge opens output devices only
    CFStringRef name = nullptr, uid = nullptr;
    UInt32 sz = sizeof name;
    AudioObjectPropertyAddress nameAddr{kAudioObjectPropertyName, kAudioObjectPropertyScopeGlobal,
                                        kAudioObjectPropertyElementMain};
    AudioObjectPropertyAddress uidAddr{kAudioDevicePropertyDeviceUID, kAudioObjectPropertyScopeGlobal,
                                       kAudioObjectPropertyElementMain};
    if (AudioObjectGetPropertyData(id, &nameAddr, 0, nullptr, &sz, &name) != noErr)
      continue;
    sz = sizeof uid;
    if (AudioObjectGetPropertyData(id, &uidAddr, 0, nullptr, &sz, &uid) != noErr)
    {
      CFRelease(name);
      continue;
    }
    names.push_back(cfString(name));
    uids.push_back(cfString(uid));
    CFRelease(name);
    CFRelease(uid);
  }
  const int i = rackbridge::input::matchDevice(names, configured);
  return i >= 0 ? uids[size_t(i)] : std::string();
}

// A centred bar for -10..+10 V: the last block's mean as the bar, the held peak as a tick.
class VoltsMeter final : public IControl
{
public:
  explicit VoltsMeter(const IRECT& bounds) : IControl(bounds) { mIgnoreMouse = true; }
  void Set(double volts, double peak)
  {
    mVolts = volts;
    mPeak = peak;
    SetDirty(false);
  }
  void Draw(IGraphics& g) override
  {
    const IRECT r = mRECT;
    g.FillRect(COLOR_DARK_GRAY, r);
    const float mid = r.MW();
    const auto x = [&](double v) { return float(mid + std::clamp(v, -10.0, 10.0) / 10.0 * r.W() / 2.0); };
    g.FillRect(COLOR_LIGHT_GRAY, IRECT(std::min(mid, x(mVolts)), r.T + 3.f, std::max(mid, x(mVolts)), r.B - 3.f));
    g.DrawLine(COLOR_WHITE, mid, r.T, mid, r.B);
    g.DrawLine(COLOR_ORANGE, x(mPeak), r.T, x(mPeak), r.B, nullptr, 2.f);
    g.DrawLine(COLOR_ORANGE, x(-mPeak), r.T, x(-mPeak), r.B, nullptr, 2.f);
  }

private:
  double mVolts{0.0}, mPeak{0.0};
};

}  // namespace

RackBridgeInput::RackBridgeInput(const InstanceInfo& info)
: Plugin(info, MakeConfig(kNumParams, kNumPresets))
{
  GetParam(kParamInput)->InitEnum("Input", 0, {"ES-8 in 1", "ES-8 in 2", "ES-8 in 3", "ES-8 in 4"});
  mNoDevice = envFlagSet("RACKBRIDGE_NO_DEVICE");   // the smoke test and auval: no CoreAudio device reads
  mConfigPath = rackbridge::input::configPath(std::getenv("RACKBRIDGE_CONFIG_DIR"), std::getenv("HOME"));
  LoadConfig(true);   // main: the first block already has the trims (auval and the smoke test pump no idle timer)

#if IPLUG_EDITOR
  mMakeGraphicsFunc = [&]() { return MakeGraphics(*this, PLUG_WIDTH, PLUG_HEIGHT, PLUG_FPS, 1.f); };
  mLayoutFunc = [&](IGraphics* g) {
    g->AttachPanelBackground(COLOR_GRAY);
    g->LoadFont("Roboto-Regular", ROBOTO_FN);
    const IRECT b = g->GetBounds().GetPadded(-10.f);
    g->AttachControl(new IVTabSwitchControl(b.GetFromTop(30.f), kParamInput, {"In 1", "In 2", "In 3", "In 4"}, ""));
    g->AttachControl(new ITextControl(b.GetFromTop(80.f).GetFromBottom(40.f), "0.000 V", IText(36.f)), kCtrlTagVolts);
    g->AttachControl(new VoltsMeter(b.GetFromTop(104.f).GetFromBottom(18.f)), kCtrlTagMeter);
    g->AttachControl(new ITextControl(b.GetFromTop(132.f).GetFromBottom(22.f), "", IText(13.f)), kCtrlTagStatus);
    g->AttachControl(new ITextControl(b.GetFromTop(156.f).GetFromBottom(22.f), "", IText(13.f, COLOR_ORANGE)),
                     kCtrlTagWarning);
  };
#endif
}

RackBridgeInput::~RackBridgeInput()
{
  // The AUv2 may dispose of the plug-in on the host's thread while iPlug2's timer still calls OnIdle on main
  // (RackBridge.mm's destructor): retire, then wait for a tick in flight (bounded: the host's disposal goes on).
  mRetired.store(true);
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
  while (mIdleTicks.load() != 0 && std::chrono::steady_clock::now() < deadline)
    std::this_thread::yield();
}

void RackBridgeInput::ProcessBlock(sample** inputs, sample** outputs, int nFrames)
{
  const int nIn = NInChansConnected();
  const int nOut = NOutChansConnected();
  const int input = std::clamp(GetParam(kParamInput)->Int(), 0, 3);
  BlockFacts f;
  double gain = 0.0, offset = 0.0;
  mTrims[size_t(input)].load(gain, offset);   // one load: this block's gain and offset are one trim's
  rackbridge::input::processBlock(nIn > 0 ? inputs[0] : nullptr, nIn > 1 ? inputs[1] : nullptr, outputs, nOut, nFrames,
                                  gain, offset, f);
  // Lock-free hand-off to main: the peak as a running maximum main takes, the mean as the last block's, the warnings
  // as bits main takes.
  double peak = mPeakVolts.load(std::memory_order_relaxed);
  while (f.peakVolts > peak && !mPeakVolts.compare_exchange_weak(peak, f.peakVolts, std::memory_order_relaxed))
  {
  }
  if (f.frames > 0)
    mLastVolts.store(f.sumVolts / double(f.frames), std::memory_order_relaxed);
  const uint32_t bits = (f.channelsDiffer ? 1u : 0u) | (f.clipped ? 2u : 0u) | (f.outOfRange ? 4u : 0u);
  if (bits)
    mWarnBits.fetch_or(bits, std::memory_order_relaxed);
}

void RackBridgeInput::LoadConfig(bool force)
{
  bool changed = force;
  struct stat st{};
  if (mConfigPath.empty() || ::stat(mConfigPath.c_str(), &st) != 0)
  {
    if (mConfigStamp != -1)
      changed = true;
    mConfigStamp = -1;   // gone or never there: no trims, every input reads raw
    mChoice.config = rackbridge::StudioConfig{};
  }
  else
  {
    const long long stamp = (long long) st.st_mtimespec.tv_sec * 1000000000LL + st.st_mtimespec.tv_nsec;
    if (force || stamp != mConfigStamp)
    {
      mConfigStamp = stamp;
      std::ifstream file(mConfigPath, std::ios::binary);
      std::stringstream text;
      text << file.rdbuf();
      std::string error;
      std::optional<rackbridge::StudioConfig> c = rackbridge::studioConfigFromJson(text.str(), error);
      if (c)
      {
        mChoice.config = std::move(*c);
        changed = true;
      }
      // else a file being rewritten (the bridge saves atomically, so rarely): the next change reads it again
    }
  }
  // The device identity at every poll, whether or not the file changed (M4 review: an interface swapped for another
  // with the same name, or one that appears later); the trims go to render only when the picks were computed again.
  const bool noDevice = mNoDevice;
  if (mChoice.refresh([noDevice](const std::string& name) { return noDevice ? std::string() : deviceUidFor(name); },
                      changed))
    for (int i = 0; i < 4; ++i)
      mTrims[size_t(i)].store(mChoice.picks[size_t(i)].gain, mChoice.picks[size_t(i)].offset);
}

void RackBridgeInput::OnIdle()
{
  struct Tick
  {
    std::atomic<int>& n;
    explicit Tick(std::atomic<int>& a) : n(a) { n.fetch_add(1); }
    ~Tick() { n.fetch_sub(1); }
  } tick(mIdleTicks);
  if (mRetired.load())
    return;
  const auto now = std::chrono::steady_clock::now();
  if (now - mLastConfigPoll >= kConfigPoll)
  {
    mLastConfigPoll = now;
    LoadConfig(false);
  }
  const double peak = mPeakVolts.exchange(0.0, std::memory_order_relaxed);
  if (peak >= mPeakShown || now >= mPeakUntil)
  {
    mPeakShown = peak;
    mPeakUntil = now + kPeakHold;
  }
  const uint32_t bits = mWarnBits.exchange(0, std::memory_order_relaxed);
  if (bits)
  {
    BlockFacts f;
    f.channelsDiffer = bits & 1u;
    f.clipped = bits & 2u;
    f.outOfRange = bits & 4u;
    mWarning = rackbridge::input::warningText(f);
    mWarnUntil = now + kHold;
  }
  else if (now >= mWarnUntil)
    mWarning.clear();
#if IPLUG_EDITOR
  if (IGraphics* g = GetUI())
  {
    const int input = std::clamp(GetParam(kParamInput)->Int(), 0, 3);
    const double volts = mLastVolts.load(std::memory_order_relaxed);
    if (auto* c = g->GetControlWithTag(kCtrlTagVolts))
      c->As<ITextControl>()->SetStr(rackbridge::input::voltsText(volts).c_str());
    if (auto* c = g->GetControlWithTag(kCtrlTagMeter))
      static_cast<VoltsMeter*>(c)->Set(volts, mPeakShown);
    if (auto* c = g->GetControlWithTag(kCtrlTagStatus))
      c->As<ITextControl>()->SetStr(rackbridge::input::statusText(mChoice.picks[size_t(input)], input + 1).c_str());
    if (auto* c = g->GetControlWithTag(kCtrlTagWarning))
      c->As<ITextControl>()->SetStr(mWarning.c_str());
  }
#endif
}
