#include "RackBridgeInput.h"
#include "IPlug_include_in_plug_src.h"
#include "IControls.h"

#include <CoreAudio/CoreAudio.h>
#include <sys/stat.h>

#include <cstdlib>
#include <fstream>
#include <functional>
#include <sstream>
#include <thread>
#include <vector>

using rackbridge::input::BlockFacts;
using rackbridge::NamedDevice;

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

// The output devices CoreAudio lists, each with its UID and name: the list the bridge resolves a studio device in
// (resolveStudioDevice: a record's UID, else the name rule). Property reads only: no device is ever opened. Main only.
std::vector<NamedDevice> presentDevices()
{
  std::vector<NamedDevice> out;
  AudioObjectPropertyAddress addr{kAudioHardwarePropertyDevices, kAudioObjectPropertyScopeGlobal,
                                  kAudioObjectPropertyElementMain};
  UInt32 size = 0;
  if (AudioObjectGetPropertyDataSize(kAudioObjectSystemObject, &addr, 0, nullptr, &size) != noErr || size == 0)
    return out;
  std::vector<AudioDeviceID> ids(size / sizeof(AudioDeviceID));
  if (AudioObjectGetPropertyData(kAudioObjectSystemObject, &addr, 0, nullptr, &size, ids.data()) != noErr)
    return out;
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
    out.push_back(NamedDevice{cfString(uid), cfString(name)});
    CFRelease(name);
    CFRelease(uid);
  }
  return out;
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

// M7 (design §9.2): the port picker. A line naming the port; a click opens a menu of the studio's inputs grouped by
// module, an AC-coupled one greyed (not selectable). Main only (the editor); the rows come from the config poll.
class PortPicker final : public IControl
{
public:
  PortPicker(const IRECT& bounds, std::function<void(const std::string&)> onPick)
  : IControl(bounds), mOnPick(std::move(onPick))
  {
  }
  void Set(std::vector<rackbridge::input::PickerRow> rows, std::string current, std::string text)
  {
    mRows = std::move(rows);
    mCurrent = std::move(current);
    mText = std::move(text);
    SetDirty(false);
  }
  void Draw(IGraphics& g) override
  {
    g.FillRect(mMouseIsOver ? COLOR_MID_GRAY : COLOR_DARK_GRAY, mRECT);
    g.DrawText(IText(13.f, COLOR_WHITE, nullptr, EAlign::Near), mText.c_str(), mRECT.GetHPadded(-6.f).GetReducedFromRight(12.f));
    const float x = mRECT.R - 12.f, y = mRECT.MH();   // the menu's arrow
    g.FillTriangle(COLOR_WHITE, x, y - 2.5f, x + 7.f, y - 2.5f, x + 3.5f, y + 2.5f);
  }
  void OnMouseDown(float, float, const IMouseMod&) override
  {
    mMenu.Clear();
    mMenuRows = mRows;   // the rows this menu shows (a config poll may replace mRows while it is open)
    std::string group;
    for (size_t i = 0; i < mMenuRows.size(); ++i)
    {
      const rackbridge::input::PickerRow& r = mMenuRows[i];
      if (r.group != group || i == 0)
      {
        group = r.group;
        mMenu.AddItem(new IPopupMenu::Item(group.empty() ? "Other" : group.c_str(), IPopupMenu::Item::kTitle));
      }
      auto* item = new IPopupMenu::Item(r.title.c_str(), IPopupMenu::Item::kNoFlags, int(i));
      item->SetEnabled(r.selectable);
      item->SetChecked(r.port == mCurrent);
      mMenu.AddItem(item);
    }
    if (mMenuRows.empty())
      mMenu.AddItem(new IPopupMenu::Item("No input ports in config.json", IPopupMenu::Item::kDisabled));
    GetUI()->CreatePopupMenu(*this, mMenu, mRECT);
  }
  void OnPopupMenuSelection(IPopupMenu* pSelectedMenu, int) override
  {
    if (!pSelectedMenu)
      return;
    const IPopupMenu::Item* item = pSelectedMenu->GetChosenItem();
    const int i = item ? item->GetTag() : -1;
    if (i >= 0 && size_t(i) < mMenuRows.size() && mMenuRows[size_t(i)].selectable)
      mOnPick(mMenuRows[size_t(i)].port);
  }

private:
  std::function<void(const std::string&)> mOnPick;
  std::vector<rackbridge::input::PickerRow> mRows, mMenuRows;
  std::string mCurrent, mText;
  IPopupMenu mMenu;
};

}  // namespace

RackBridgeInput::RackBridgeInput(const InstanceInfo& info)
: Plugin(info, MakeConfig(kNumParams, kNumPresets))
{
  GetParam(kParamInput)->InitEnum("Input", 0, {"ES-8 in 1", "ES-8 in 2", "ES-8 in 3", "ES-8 in 4"});
  mNoDevice = envFlagSet("RACKBRIDGE_NO_DEVICE");   // the smoke test and auval: no CoreAudio device reads
  mConfigPath = rackbridge::input::configPath(std::getenv("RACKBRIDGE_CONFIG_DIR"), std::getenv("HOME"));
  {
    std::lock_guard<std::mutex> lock(mStateMutex);
    mTable = rackbridge::StudioTable(mConfig.studio);
  }
  LoadConfig(true);   // main: the first block already has the trims (auval and the smoke test pump no idle timer)

#if IPLUG_EDITOR
  mMakeGraphicsFunc = [&]() { return MakeGraphics(*this, PLUG_WIDTH, PLUG_HEIGHT, PLUG_FPS, 1.f); };
  mLayoutFunc = [&](IGraphics* g) {
    g->AttachPanelBackground(COLOR_GRAY);
    g->LoadFont("Roboto-Regular", ROBOTO_FN);
    const IRECT b = g->GetBounds().GetPadded(-10.f);
    g->AttachControl(new IVTabSwitchControl(b.GetFromTop(30.f), kParamInput, {"In 1", "In 2", "In 3", "In 4"}, ""),
                     kCtrlTagInputTabs);
    g->AttachControl(new ITextControl(b.GetFromTop(30.f), rackbridge::input::kFromPickerText, IText(13.f)),
                     kCtrlTagFromPicker);
    g->AttachControl(new PortPicker(b.GetFromTop(58.f).GetFromBottom(24.f), [this](const std::string& port) { PickPort(port); }),
                     kCtrlTagPicker);
    g->AttachControl(new ITextControl(b.GetFromTop(108.f).GetFromBottom(40.f), "0.000 V", IText(36.f)), kCtrlTagVolts);
    g->AttachControl(new VoltsMeter(b.GetFromTop(132.f).GetFromBottom(18.f)), kCtrlTagMeter);
    g->AttachControl(new ITextControl(b.GetFromTop(160.f).GetFromBottom(22.f), "", IText(13.f)), kCtrlTagStatus);
    g->AttachControl(new ITextControl(b.GetFromTop(184.f).GetFromBottom(22.f), "", IText(13.f, COLOR_ORANGE)),
                     kCtrlTagWarning);
    g->GetControlWithTag(kCtrlTagFromPicker)->Hide(true);
    mShownVersion = ~uint64_t(0);   // a new editor: OnIdle fills the picker and the texts at its next tick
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
  // Decision 52: one seqlocked read (a torn one keeps the last good copy), automation's request applied while the port
  // is an es8 input, then the chosen snapshot's gain and offset, or silence when it is not valid. No lock, no string.
  mView.update(mCell);
  const rackbridge::input::InputProcessing& p = mView.chosen(mRequestedEs8.load(std::memory_order_acquire));
  BlockFacts f;
  rackbridge::input::playBlock(p, nIn > 0 ? inputs[0] : nullptr, nIn > 1 ? inputs[1] : nullptr, outputs, nOut, nFrames, f);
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

void RackBridgeInput::OnParamChange(int paramIdx)
{
  // VST3 and AU call this on the render thread for automation (and on main for the editor, on the state thread inside
  // UnserializeParams): no lock, no string, one store.
  if (paramIdx == kParamInput)
    mRequestedEs8.store(int8_t(std::clamp(GetParam(kParamInput)->Int(), 0, 3)), std::memory_order_release);
}

void RackBridgeInput::PublishLocked()
{
  const std::string port = rackbridge::input::effectivePort(mInputPort, GetParam(kParamInput)->Int());
  const rackbridge::input::Publication p = rackbridge::input::publication(mConfig, mTable, mPresent, port);
  mCell.publish(p.current, p.es8);
  ++mSelectionVersion;
}

bool RackBridgeInput::SerializeState(IByteChunk& chunk) const
{
  std::lock_guard<std::mutex> lock(mStateMutex);
  // Automation's request not folded yet (no idle tick since: auval, an offline bounce) is saved as folded, so the
  // state recalls what the instance plays.
  const std::vector<uint8_t> header =
    rackbridge::input::chunkHeader(rackbridge::input::foldRequest(mInputPort, mRequestedEs8.load(std::memory_order_acquire)));
  chunk.PutBytes(header.data(), int(header.size()));
  return SerializeParams(chunk);
}

int RackBridgeInput::UnserializeState(const IByteChunk& chunk, int startPos)
{
  // The whole chunk is validated before anything is committed (Decision 41): the header and its JSON, then every
  // parameter finite. A refusal changes nothing.
  rackbridge::input::ChunkState st;
  std::string error;
  const uint8_t* data = chunk.GetData();
  const size_t size = size_t(std::max(chunk.Size(), 0));
  if (startPos < 0 || !rackbridge::input::parseChunk(data, size, size_t(startPos), st, error) ||
      !rackbridge::input::paramsFinite(data, size, st.paramsAt, NParams()))
  {
#if defined(VST3_API)
    // iPlug2's VST3 setState seeks to the position this returns, unchecked, and reads the wrapper's bypass word there
    // (IPlugVST3_Common.h); its getState writes that word after the state. So a refused state hands it the stream's last
    // four bytes (the bypass as saved), or its end when there is no room for a word after the state (nothing to read:
    // not bypassed); never startPos (our magic would read as "bypassed") and never -1.
    return size > size_t(startPos) + 4 ? int(size) - 4 : int(size);
#else
    return startPos;   // AU's SetState: 0 is its "invalid property value"
#endif
  }
  std::lock_guard<std::mutex> lock(mStateMutex);
  const int pos = UnserializeParams(chunk, int(st.paramsAt));   // OnParamChange runs inside: it only stores the request
  mInputPort = st.framed ? st.inputPort : std::nullopt;         // a v0.1 state clears the port: the parameter decides
  if (const int i = rackbridge::input::inputParamOf(mInputPort); i >= 0)
    GetParam(kParamInput)->Set(double(i));                      // an es8 port and the parameter follow each other
  mRequestedEs8.store(-1, std::memory_order_release);           // the recalled port is the selection now
  PublishLocked();   // a block processed before the next idle tick already plays the recalled port
  return pos;
}

void RackBridgeInput::PickPort(const std::string& port)
{
  int es8 = -1;
  {
    std::lock_guard<std::mutex> lock(mStateMutex);
    mInputPort = port;
    es8 = rackbridge::input::inputParamOf(mInputPort);
    if (es8 >= 0)
      GetParam(kParamInput)->Set(double(es8));
    mRequestedEs8.store(-1, std::memory_order_release);
    PublishLocked();
  }
  // The host's automation lane and the tabs follow an es8 port (outside the lock: the host may call back into the state).
  if (es8 >= 0)
  {
    const double normalized = GetParam(kParamInput)->ToNormalized(double(es8));
    BeginInformHostOfParamChangeFromUI(kParamInput);
    SendParameterValueFromUI(kParamInput, normalized);
    EndInformHostOfParamChangeFromUI(kParamInput);
    SendParameterValueFromDelegate(kParamInput, normalized, true);
  }
}

void RackBridgeInput::LoadConfig(bool force)
{
  // The file and the device list are read outside the lock (main: the only thread that touches the HAL); writers off
  // main use the last list.
  bool changed = force;
  std::optional<rackbridge::StudioConfig> read;
  struct stat st{};
  if (mConfigPath.empty() || ::stat(mConfigPath.c_str(), &st) != 0)
  {
    if (mConfigStamp != -1)
      changed = true;
    if (changed)
      read = rackbridge::StudioConfig{};   // gone or never there: no trims, v0.1's studio, every input raw
    mConfigStamp = -1;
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
      read = rackbridge::studioConfigFromJson(text.str(), error);
      // nullopt: a file being rewritten (the bridge saves atomically, so rarely): the next change reads it again
    }
  }
  // The devices at every poll, whether or not the file changed (M4 review: an interface swapped for another with the
  // same name, or one that appears later, picks that device's trims).
  std::vector<NamedDevice> present = mNoDevice ? std::vector<NamedDevice>{} : presentDevices();
  std::lock_guard<std::mutex> lock(mStateMutex);
  if (read)
  {
    mConfig = std::move(*read);
    mTable = rackbridge::StudioTable(mConfig.studio);
  }
  mPresent = std::move(present);
  PublishLocked();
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
  // The reconciliation: automation's request folded into the port (an es8 port follows it, another module's ignores it).
  // The request is read under the lock (Task 19 review #2): an AU SetState on the host's state thread clears it with the
  // recall, so an older request read before the lock could otherwise be folded over the recalled port.
  {
    std::lock_guard<std::mutex> lock(mStateMutex);
    if (int8_t req = mRequestedEs8.load(std::memory_order_acquire); req >= 0)
    {
      mInputPort = rackbridge::input::foldRequest(mInputPort, req);
      PublishLocked();
      mRequestedEs8.compare_exchange_strong(req, int8_t(-1), std::memory_order_acq_rel);   // a newer request stays
    }
  }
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
    const double volts = mLastVolts.load(std::memory_order_relaxed);
    if (auto* c = g->GetControlWithTag(kCtrlTagVolts))
      c->As<ITextControl>()->SetStr(rackbridge::input::voltsText(volts).c_str());
    if (auto* c = g->GetControlWithTag(kCtrlTagMeter))
      static_cast<VoltsMeter*>(c)->Set(volts, mPeakShown);
    if (auto* c = g->GetControlWithTag(kCtrlTagWarning))
      c->As<ITextControl>()->SetStr(mWarning.c_str());
    // The selection's lines, when it changed (a publication) or the editor is new.
    std::unique_lock<std::mutex> lock(mStateMutex);
    if (mShownVersion != mSelectionVersion)
    {
      mShownVersion = mSelectionVersion;
      const std::string port = rackbridge::input::effectivePort(mInputPort, GetParam(kParamInput)->Int());
      const rackbridge::input::PortView v = rackbridge::input::portView(mConfig, mTable, mPresent, port);
      std::vector<rackbridge::input::PickerRow> rows = rackbridge::input::pickerRows(mConfig, mTable);
      lock.unlock();
      const bool fromPicker = v.processing.es8Index < 0;   // another module's port: the parameter is ignored
      if (auto* c = g->GetControlWithTag(kCtrlTagInputTabs))
        c->Hide(fromPicker);
      if (auto* c = g->GetControlWithTag(kCtrlTagFromPicker))
        c->Hide(!fromPicker);
      if (auto* c = g->GetControlWithTag(kCtrlTagPicker))
        static_cast<PortPicker*>(c)->Set(std::move(rows), port, rackbridge::input::pickerText(v));
      if (auto* c = g->GetControlWithTag(kCtrlTagStatus))
        c->As<ITextControl>()->SetStr(rackbridge::input::statusText(v).c_str());
    }
  }
#endif
}
