// Golden test for the editor snapshot: plugin::snapshotJson() (RackBridge/snapshot_json.cpp, the code the plug-in
// runs) must produce exactly the bytes of the eleven committed fixtures that the Swift decoder's tests read
// (tests/RackBridgeUICoreTests/Fixtures). Any change to a key, a type (an integer written as a double) or the
// ordering fails here; update the fixtures deliberately with
//   RACKBRIDGE_WRITE_FIXTURES=1 RackBridge/tests/run_snapshot_golden.sh
// and then make `swift test` pass against them.
//
//   snapshot_golden <fixture dir>           compare (fails when a fixture is missing or differs)
//   snapshot_golden <fixture dir> --write   (re)write the fixtures

#include "snapshot_json.h"
#include "studio_commands.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <sstream>
#include <string>
#include <vector>

#include "rackbridge/config.h"
#include "rackbridge/studio.h"
#include "rackbridge/studio_table.h"

using rackbridge::plugin::SnapshotData;

namespace {

SnapshotData noDevice();

// Schema 7: the studio as BuildSnapshot shows it: its JSON (config.json v3's writer), its devices with `status`, every
// port of its table (no owner yet), the instance's device (module es8's), Live's device, the instance device's input
// ports (no meter, no trim) and the volts of its level and Cv12 outputs (none yet: no cycle).
void setStudio(SnapshotData& s, const rackbridge::Studio& studio, const std::string& status)
{
  const rackbridge::StudioTable table(studio);
  s.studio.json = rackbridge::studioJson(studio);
  s.studio.devices.clear();
  for (const rackbridge::StudioDevice& d : studio.devices)
    s.studio.devices.push_back({d.id, d.uid, d.name, d.id == studio.devices[0].id ? status : "stopped", ""});
  s.studio.ports = rackbridge::plugin::studioPorts(studio, table);
  s.instanceDevice = studio.devices[0].id;
  s.liveDevice = {studio.liveDevice.uid, studio.liveDevice.name, studio.liveDevice.channel};
  s.inputs.ports.clear();
  for (const int i : table.deviceInputs(s.instanceDevice))
  {
    const rackbridge::TableInput* in = table.input(i);
    SnapshotData::Inputs::InputPort p;
    p.name = in->name;
    p.label = in->label;
    p.channel = in->channel;
    s.inputs.ports.push_back(p);
  }
  s.mod.outputVolts.clear();
  for (const rackbridge::TableOutput& o : table.outputs())
    if (o.device == s.instanceDevice && o.kind != rackbridge::JackKind::Gate)
      s.mod.outputVolts.emplace_back(o.name, std::nullopt);
}

// The studio v2's defaults migrate to (the Clarett with the ES-8 over ADAT on outs 11-18 and ins 13-16, the ES-5 on
// es8 pair 4), as every fixture before schema 7 had it; `k` for a variation of those keys.
void setMigratedStudio(SnapshotData& s, const std::string& status, const rackbridge::LegacyKeys& k = {})
{
  setStudio(s, rackbridge::migratedStudio(k), status);
}

SnapshotData::Port& port(SnapshotData& s, const std::string& name)
{
  for (SnapshotData::Port& p : s.studio.ports)
    if (p.name == name)
      return p;
  std::fprintf(stderr, "FAIL: the fixture's studio has no port %s\n", name.c_str());
  std::exit(1);
}

void setOutputVolts(SnapshotData& s, const std::string& name, double volts)
{
  for (auto& [n, v] : s.mod.outputVolts)
    if (n == name)
    {
      v = volts;
      return;
    }
  std::fprintf(stderr, "FAIL: the fixture's device has no level output %s\n", name.c_str());
  std::exit(1);
}

// The Clarett 8Pre Thunderbolt and the Mac's speakers as CoreAudio lists them (snapshot 7's detected devices).
SnapshotData::Detected clarett() { return {"AppleUSBAudioEngine:Focusrite:Clarett 8Pre:1:1", "Clarett 8Pre", 26, 20, 48000, {}, {}}; }

// The Clarett 8Pre Thunderbolt's twenty inputs as CoreAudio names them (measured 2026-10-29), one interleaved stream:
// every channel is metered; input 13, "ADAT 1", is ES-8 in 1 over ADAT. Then the ES-8's own four.
std::vector<SnapshotData::Calibration::Input> inputDevices()
{
  return {{"Clarett 8Pre", "AppleUSBAudioEngine:Focusrite:Clarett 8Pre:1:1",
           {"Input 1", "Input 2", "Input 3", "Input 4", "Input 5", "Input 6", "Input 7", "Input 8", "S/PDIF 1", "S/PDIF 2",
            "Loop 1", "Loop 2", "ADAT 1", "ADAT 2", "ADAT 3", "ADAT 4", "ADAT 5", "ADAT 6", "ADAT 7", "ADAT 8"}},
          {"ES-8", "ES-8:uid", {"In 1", "In 2", "In 3", "In 4"}}};
}

// Instance 7, running on a Clarett at 48 kHz: clock and run claimed, reset chosen on ES-8 out 7 (reserved for the
// ES-5 data, so it is in portErrors), a second instance (2, "Drums é") holding ES-8 out 1, an eviction, a refused
// command. The clock is active (the renderer accepted its ClockPorts). The Voice and CV settings, kept while the role
// is Clock, are filled so every schema-2/3 key carries a non-default value somewhere; a test level is on and the
// library holds two tables. Every counter differs from the others so a swapped field shows.
SnapshotData running()
{
  SnapshotData s;
  s.instanceId = 7;
  s.hostSampleRate = 48000;
  s.hostBlockSize = 512;
  s.lastBlockFrames = 256;
  s.lastCycleOffset = 256;
  s.commandError = "setPort: unknown port \"es9.out1\"";
  s.instance.version = 2;
  s.instance.role = "clock";
  s.instance.label = "Clock A";
  s.instance.labelFollowsTrack = false;
  s.instance.clockPort = "es5.gate1";
  s.instance.runPort = "es5.gate2";
  s.instance.resetPort = "es8.out7";
  SnapshotData::Instance::Voice& v = s.instance.voice;
  v.mode = "poly";
  v.legato = true;
  v.voices = 3;
  v.slots[0].pitchPort = "es8.out3";
  v.slots[1] = {"es8.out2", "es5.gate2", "out2 Cwejman VCO-6 green", "es8.out3", 10.0, "es8.out6"};   // measured on out 3: the orange note
  v.slots[2].pitchPort = "es8.out4";
  v.velocityPort = "es8.out5";
  v.velocityRange = "8v";
  v.modPort = std::nullopt;
  v.modSource = "aftertouch";
  s.instance.cv[0] = {std::nullopt, "0to5", 5.0};
  s.instance.cv[7] = {"es8.out8", "pm10", 250.0};
  s.portErrors = {{"reset", "ES-5 data"}};
  setMigratedStudio(s, "running");

  SnapshotData::Bridge& b = s.bridge;
  b.state = "running";
  b.device = "Clarett 8Pre";
  b.error = "";
  b.warning = "silence not confirmed before stop";
  b.sampleRate = 48000;
  b.bufferFrames = 512;
  b.generation = 3;
  b.instances = 2;
  b.clocks = 2;
  b.renderOrder = "after-host";
  b.late = 1;
  b.lateAnchors = 2;
  b.dropped = 3;
  b.overloads = 4;
  b.badCycles = 5;
  b.pushFailures = 6;
  b.zombies = 7;
  b.cycles = 123456789;
  b.rejected = 8;
  b.refused = 13;
  b.fenced = 14;
  b.clockActive = true;
  b.evicted = 9;
  b.lastEviction = SnapshotData::Eviction{"es8.out7", 2, "Drums é", "ES-5 data"};
  b.restartRequested = true;
  b.rewinds = 10;
  b.registryRevision = 11;
  b.liveDevice = "Clarett 8Pre";   // schema 7: Live on the engine's own device (not foreign)

  s.config.trimMs = -0.4;
  s.config.outputTrims = {{"es8.out2", {1.02, -0.001}}};

  port(s, "es8.out1").owner = SnapshotData::Owner{2, "Drums é", "clock", "clock"};
  port(s, "es5.gate1").owner = SnapshotData::Owner{7, "Clock A", "clock", "clock"};
  port(s, "es5.gate2").owner = SnapshotData::Owner{7, "Clock A", "clock", "run"};
  s.devices = {clarett(), {"BuiltInSpeakerDevice", "MacBook Pro Speakers", 2, 0, 44100, {}, {}}};
  s.producer = {12, 2, 1};
  s.test = SnapshotData::Test{"es8.out3", 5.0, false};
  s.calibrations = {"Linear check", "out2 Cwejman VCO-6 green"};
  // Schema 3: the panel this instance opened on voice 1 while it was a Voice stays open, aborted with roleChanged: the
  // role went to Clock during the fine pass (ValidateCalibration's run check). The hold went back and the capture
  // stopped (no listen, no holder: no other run); the inputs listed at the open and the sweep as far as it got stay.
  SnapshotData::Calibration& c = s.calibration;
  c.voice = 1;
  c.phase = "aborted";
  c.asking = false;
  c.inputs = inputDevices();
  c.sweep = SnapshotData::Calibration::Sweep{37, 131, 0.25, 329.6, {{-4.0, -12.5}, {0.0, 3.25}, {0.25, 4.0}}, 0.75};
  c.error = "roleChanged";
  // Schema 4 (M4): the Voice, CV and Mixer routes kept while the role is Clock (the Clock role has none, so no route
  // clip); the inputs on, two of them trimmed (their meters say so) and read by two instances, one clipping; an output
  // clip; the trim run done.
  SnapshotData::Route p;
  p.id = 3;
  p.source = "es8.in2";
  p.dest = "pitch";
  p.index = 0;
  p.mode = "raw";
  p.on = false;
  p.amount = -0.5;
  p.offset = 1.25;
  p.slewMs = 40.0;
  SnapshotData::Route q;
  q.id = 7;
  q.index = 1;
  q.quantize = true;
  SnapshotData::Route f;
  f.id = 9;
  f.source = "es8.in4";
  f.dest = "fine";
  f.index = 2;
  f.amount = 2.0;
  f.offset = -12.0;
  s.instance.voice.routes = {p, q, f};
  SnapshotData::Route cv;
  cv.id = 1;
  cv.source = "es8.in3";
  cv.dest = "cvLevel";
  cv.index = 8;
  cv.offset = 25.0;
  s.instance.cvRoutes = {cv};
  SnapshotData::Route m;
  m.id = 2;
  m.source = "env2";   // schema 5: a generator source
  m.dest = "mixer";
  m.index = 2;
  m.slewMs = 5.0;
  s.instance.mixer = {{"", "es8.out2", "", "", "", "es8.out6", "", ""}, {m}, {}};
  // Schema 5 (M5): every role's generators kept while the role is Clock, each key off its default somewhere; an Aux
  // route on voice 2 (whose Aux port is ES-8 out 6). No values: the Clock role has no bank.
  SnapshotData::Route x;
  x.id = 11;
  x.source = "env1";
  x.dest = "aux";
  x.index = 2;
  x.amount = 0.5;
  s.instance.voice.routes.push_back(x);
  SnapshotData::Lfo& vl = s.instance.voice.mod.lfo[0];
  vl.shape = "square";
  vl.rateMode = "sync";
  vl.rateHz = 2.5;
  vl.division = "1/8";
  vl.divisionKind = "dotted";
  vl.phase = 90.0;
  vl.polarity = "unipolar";
  vl.width = 25.0;
  vl.resetOnTransport = true;
  vl.resetOnNote = true;
  SnapshotData::Env& ve = s.instance.voice.mod.env[0];
  ve.trigger = "gate";
  ve.attackMs = 5.0;
  ve.decayMs = 120.0;
  ve.releaseMs = 800.0;
  ve.sustain = 40.0;
  ve.curve = 0.5;
  s.instance.cvMod.env[1] = {"input", 1.0, 2000.0, 50.0, 100.0, -1.0, 3, "es8.in3", -2.5, "2bars", "triplet", false};
  s.instance.mixer.mod.lfo[1].shape = "smoothRandom";
  s.instance.mixer.mod.lfo[1].rateHz = 0.05;
  s.instance.mixer.mod.env[0].trigger = "grid";
  s.instance.mixer.mod.env[0].division = "4bars";
  s.instance.mixer.mod.env[0].resetOnTransport = true;
  SnapshotData::Inputs& in = s.inputs;
  in.allowed = true;
  in.enabled = true;
  in.on = true;
  in.lost = 15;
  in.nonFinite = 16;
  in.ports[0].meter = {2.5, 2.25, false, true, true, {"Bass", "Lead é"}};
  in.ports[1].meter = {9.75, -0.5, true, true, false, {"Bass"}};
  in.ports[2].meter = {0.0, 0.0, false, true, true, {}};   // ports[2]'s trim is stored: its volts are trimmed
  in.ports[3].meter = {0.0, 0.0, false, false, false, {}};
  in.ports[0].trim = SnapshotData::Inputs::Trim{10.42, -0.012, "es8.out2", "2026-10-30T09:05:00", {0.8, -1.1}};
  in.ports[2].trim = SnapshotData::Inputs::Trim{9.97, 0.004, "es8.out5", "2026-10-30T09:07:30", {-0.3, 0.6}};
  s.mod.outputClips = {"es8.out4"};
  s.mod.dropped = 1;
  SnapshotData::TrimRun& t = s.trim;
  t.inputPort = "es8.in1";
  t.referencePort = "es8.out2";
  t.phase = "result";
  t.step = 7;
  t.of = 7;
  t.volts = 3.0;
  t.result = SnapshotData::TrimRun::Result{10.42, -0.012, {0.8, -1.1}};
  return s;
}

// RACKBRIDGE_NO_DEVICE before the first real-time block (errata, Task 15 (6)): the bridge has not tried to start,
// so it reads "stopped" with no error; nothing is enumerated, nothing claimed, ES-8 out 7 reserved for the ES-5.
// Everything else at its default: no clock entry, no test level, an empty calibration library.
SnapshotData noDevice()
{
  SnapshotData s;
  s.instanceId = 1;
  s.hostSampleRate = 44100;
  s.hostBlockSize = 512;
  s.instance.label = "Clock";
  s.bridge.state = "stopped";
  s.bridge.device = "Clarett";
  s.bridge.instances = 1;
  s.bridge.liveDevice = "Clarett";   // as configured: nothing resolved yet
  s.config.trimMs = 0.0;
  setMigratedStudio(s, "stopped");
  return s;
}

// A Voice instance ("Bass", id 1) on the running Clarett at 48 kHz, voice 1 on ES-8 out 1 and ES-5 gate 1 (both
// claimed: openCalibration needs the pitch port claimed, and a held panel ends once the bridge stops), one table in the
// library that voice 1 plays. The base of the three panel fixtures below; every other key at the no-device defaults.
SnapshotData voiceRunning()
{
  SnapshotData s = noDevice();
  s.instance.role = "voice";
  s.instance.label = "Bass";
  s.instance.voice.slots[0] = {"es8.out1", "es5.gate1", "VCO-6 green 2026-10-29", "es8.out1", 10.0, std::nullopt};
  s.bridge.state = "running";
  s.bridge.device = "Clarett 8Pre";
  s.bridge.sampleRate = 48000;
  s.bridge.bufferFrames = 256;
  s.bridge.generation = 1;
  s.bridge.liveDevice = "Clarett 8Pre";
  s.studio.devices[0].status = "running";
  s.devices = {clarett()};
  port(s, "es8.out1").owner = SnapshotData::Owner{1, "Bass", "voice", "pitch1"};
  port(s, "es5.gate1").owner = SnapshotData::Owner{1, "Bass", "voice", "gate1"};
  s.calibrations = {"VCO-6 green 2026-10-29"};
  s.calibration.inputs = inputDevices();
  s.calibration.holder = SnapshotData::Calibration::Holder{1, 1, "Bass"};   // this instance holds the run
  // Schema 5: a running Voice has a route bank (PushRoutes publishes one with no routes), so the plug-in sends its four
  // generators' values: the default LFOs (1 Hz sines) alike, the default Loop envelopes alike.
  s.mod.values = std::array<double, 4>{{2.5, 2.5, 6.25, 6.25}};
  // Schema 6: where the generators are (LFO phases, envelope positions and stages) and the outputs' volts.
  s.mod.phases = std::array<double, 4>{{0.0625, 0.0625, 0.625, 0.625}};
  s.mod.stages = std::array<std::string, 2>{{"attack", "attack"}};
  s.mod.rates = std::array<double, 2>{{1.0, 1.0}};
  s.mod.seq = 18u;
  for (const auto& [name, volts] : std::vector<std::pair<const char*, double>>{
           {"es8.out1", -0.75}, {"es8.out3", 0.0}, {"es8.out4", 0.0}, {"es8.out5", 0.0}, {"es8.out6", 0.0}})
    setOutputVolts(s, name, volts);   // out 2 not written as a level, out 7 the ES-5 word, out 8 none yet
  return s;
}

// The panel at the end of a run (schema 3): a result with an absent note and two warnings, the fine pass's last step
// and curve, this instance still holding the run (the hold goes back at Save or Discard), and the selected library
// table with its sidecar's curve. The capture stopped at the result: no listen.
SnapshotData calibrationResult()
{
  SnapshotData s = voiceRunning();
  SnapshotData::Calibration& c = s.calibration;
  c.voice = 1;
  c.phase = "result";
  c.sweep = SnapshotData::Calibration::Sweep{109, 109, 6.0, 1046.5, {{-3.0, -20.5}, {1.5, 0.5}, {6.0, 8.25}}, 2.0};
  c.result = SnapshotData::Calibration::Result{12, 120, 1.75, 2.0, -3.0, 6.0,
                                               {{116, "octaveJump", 6.92}}, {"drift", "clipping"}};
  SnapshotData::Calibration::Library l;
  l.name = "VCO-6 green 2026-10-29";
  l.imported = false;
  l.outputPort = "es8.out1";
  l.date = "2026-10-29T14:05:09";
  l.a4 = 442.0;
  l.trackedLo = -3.0;
  l.trackedHi = 6.0;
  l.driftCents = 2.0;
  l.worstCents = 1.75;
  l.absent = 1;
  l.warnings = {"drift"};
  l.points = {{-3.0, -20.5}, {6.0, 8.25}};
  c.library = l;
  // Schema 4: a pitch route on every voice from ES-8 in 1 clipped before the run held the voice.
  SnapshotData::Route r;
  r.id = 5;
  r.index = 0;
  s.instance.voice.routes = {r};
  s.inputs.enabled = true;
  s.inputs.on = true;
  s.inputs.ports[0].meter = {1.5, 1.25, false, true, false, {"Bass"}};
  s.mod.routeClips = {5};
  return s;
}

// Listening on the Clarett's "ADAT 1" (input 13: peaks[12] is its meter) to a steady tone, with the microphone prompt
// up again: the status went back to not determined while the listen ran (a TCC reset), and setListenInput asked; the
// listen keeps metering until the answer, and startCalibration is refused meanwhile.
SnapshotData calibrationListen()
{
  SnapshotData s = voiceRunning();
  SnapshotData::Calibration& c = s.calibration;
  c.voice = 1;
  c.phase = "listen";
  c.asking = true;
  c.listen = SnapshotData::Calibration::Listen{
      "AppleUSBAudioEngine:Focusrite:Clarett 8Pre:1:1", 13, 0.25,
      {0.01, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.5, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0},
      261.6, 0.97, "steady"};
  s.inputs.asking = true;   // schema 4: the inputs' own request (a route's) went up with the same prompt
  return s;
}

// The capture could not start on the input picked (its device went away between the panel's list and the click): the
// panel stays held and the voice muted, nothing listens, and the error carries InputCapture::start's reason.
SnapshotData calibrationCaptureFailed()
{
  SnapshotData s = voiceRunning();
  SnapshotData::Calibration& c = s.calibration;
  c.voice = 1;
  c.phase = "idle";
  c.error = "captureFailed";
  c.errorDetail = "no input device with that UID";
  return s;
}

// Schema 4 (M4): a Voice instance with a pitch route the microphone has not been granted for: the permission was
// refused, the inputs stay off (the latch off, the switch on, so no input error) and the notice asks for Retry; the trim
// run refused at its +3 V check (checkFailed carries no detail); ES-8 in 4 not mapped.
SnapshotData routesDenied()
{
  SnapshotData s = voiceRunning();
  SnapshotData::Route r;
  r.id = 1;
  r.amount = 0.5;
  s.instance.voice.routes = {r};
  s.inputs.notice = "Inputs need microphone access";
  rackbridge::LegacyKeys k;
  k.ins = {{13, 14, 15, 0}};   // ES-8 in 4 not mapped
  const std::vector<SnapshotData::Port> before = s.studio.ports;
  setMigratedStudio(s, "running", k);
  for (size_t i = 0; i < before.size() && i < s.studio.ports.size(); ++i)
    s.studio.ports[i].owner = before[i].owner;
  SnapshotData::TrimRun& t = s.trim;
  t.inputPort = "es8.in3";
  t.referencePort = "es8.out5";
  t.phase = "refused";
  t.step = 7;
  t.volts = 3.0;
  t.error = "checkFailed";
  t.atVolts = 3.0;
  t.residualMv = 7.25;
  return s;
}

// Schema 4 (M4): the trim run waiting for its reference lost it to another instance (referenceLost; errorDetail is the
// reference's port error, as the plug-in copies it), and the restart that followed started output-only: the latch on,
// the inputs off, inputError the client's plan refusal (io_cycle.cpp planInputs).
SnapshotData inputsFailed()
{
  SnapshotData s = voiceRunning();
  SnapshotData::Route r;
  r.id = 2;
  r.source = "es8.in4";
  r.index = 1;
  s.instance.voice.routes = {r};
  s.portErrors = {{"reference", "taken by Drums é (cv1)"}};
  s.inputs.enabled = true;
  s.inputs.on = false;
  s.inputs.error = "ES-8 in 4: input format is not float32";
  SnapshotData::TrimRun& t = s.trim;
  t.inputPort = "es8.in4";
  t.referencePort = "es8.out3";
  t.phase = "aborted";
  t.error = "referenceLost";
  t.errorDetail = "taken by Drums é (cv1)";
  return s;
}

// Schema 5 (M5): the dense Voice page (design §11: four modulator rows and eight routes at 420 x 320). "Lead" (id 3), two
// voices, each with an Aux port (voice 2's claim failed), every generator set: LFO 1 a synced dotted 1/8 triangle, LFO 2
// a free unipolar smooth random, Env 1 on the voices' gates, Env 2 on ES-8 in 2; eight routes from all four kinds of
// source onto pitch, fine and the Aux outputs; the live values at the last cycle; the inputs on, in 2 trimmed.
SnapshotData modulators()
{
  SnapshotData s = voiceRunning();
  s.instanceId = 3;
  s.stateLoads = 2;   // M6
  s.restoreSerial = 7;
  s.instance.label = "Lead";
  s.instance.labelFollowsTrack = false;
  s.calibration.holder.reset();
  SnapshotData::Instance::Voice& v = s.instance.voice;
  v.voices = 2;
  v.mode = "poly";
  v.slots[0] = {"es8.out1", "es5.gate1", "", std::nullopt, 10.0, "es8.out3"};
  v.slots[1] = {"es8.out2", "es5.gate2", "", std::nullopt, 10.0, "es8.out4"};
  s.portErrors = {{"aux2", "taken by Drums é (cv1)"}};
  port(s, "es8.out1").owner = SnapshotData::Owner{3, "Lead", "voice", "pitch1"};
  port(s, "es8.out2").owner = SnapshotData::Owner{3, "Lead", "voice", "pitch2"};
  port(s, "es8.out3").owner = SnapshotData::Owner{3, "Lead", "voice", "aux1"};
  port(s, "es8.out4").owner = SnapshotData::Owner{2, "Drums é", "cv", "cv1"};
  port(s, "es5.gate1").owner = SnapshotData::Owner{3, "Lead", "voice", "gate1"};
  port(s, "es5.gate2").owner = SnapshotData::Owner{3, "Lead", "voice", "gate2"};
  SnapshotData::Modulators& m = v.mod;
  m.lfo[0].shape = "triangle";
  m.lfo[0].rateMode = "sync";
  m.lfo[0].division = "1/8";
  m.lfo[0].divisionKind = "dotted";
  m.lfo[1].shape = "smoothRandom";
  m.lfo[1].rateHz = 0.25;
  m.lfo[1].polarity = "unipolar";
  m.lfo[1].phase = 180.0;
  m.env[0].trigger = "gate";
  m.env[0].attackMs = 2.0;
  m.env[0].decayMs = 450.0;
  m.env[0].sustain = 60.0;
  m.env[0].releaseMs = 1200.0;
  m.env[0].curve = 0.75;
  m.env[1].trigger = "input";
  m.env[1].input = 2;
  m.env[1].inputPort = "es8.in2";
  m.env[1].thresholdV = 2.5;
  m.env[1].attackMs = 0.5;
  m.env[1].decayMs = 30000.0;
  const auto route = [](int id, const char* source, const char* dest, int index, double amount) {
    SnapshotData::Route r;
    r.id = id;
    r.source = source;
    r.dest = dest;
    r.index = index;
    r.amount = amount;
    return r;
  };
  v.routes = {route(1, "lfo1", "fine", 0, 0.25),   route(2, "lfo2", "pitch", 0, 0.02), route(3, "env1", "aux", 0, 1.0),
              route(4, "env2", "aux", 2, -0.5),    route(5, "es8.in1", "pitch", 1, 1.0), route(6, "env1", "pitch", 2, 0.1),
              route(7, "es8.in2", "fine", 2, 2.0), route(8, "lfo1", "aux", 1, 1.0)};
  v.routes[5].quantize = true;
  v.routes[6].on = false;
  v.routes[7].offset = 5.0;
  v.routes[7].slewMs = 20.0;
  s.inputs.enabled = true;
  s.inputs.on = true;
  // In 1 delivered and read by route 5 (Lead), as inputsRead names it; in 2 read by Env 2 (route 7 is off) at 2.75 V,
  // above Env 2's 2.5 V threshold: the envelope is in its 30 s decay from 10 V towards its 7 V sustain.
  s.inputs.ports[0].meter = {1.5, 1.25, false, true, false, {"Lead"}};
  s.inputs.ports[1].meter = {3.0, 2.75, false, true, true, {"Lead"}};
  s.inputs.ports[1].trim = SnapshotData::Inputs::Trim{10.31, 0.006, "es8.out2", "2026-11-03T10:00:00", {0.4, -0.2}};
  s.mod.values = std::array<double, 4>{{-2.5, 7.25, 6.0, 9.25}};
  s.mod.routeClips = {8};
  s.mod.phases = std::array<double, 4>{{0.875, 0.375, 0.5, 0.25}};
  s.mod.stages = std::array<std::string, 2>{{"sustain", "decay"}};
  s.mod.rates = std::array<double, 2>{{2.0, 8.0}};   // LFO 2 synced at 8 Hz: two cycles between two snapshots
  s.mod.seq = 4242u;
  for (const auto& [name, volts] : std::vector<std::pair<const char*, double>>{{"es8.out1", 0.5},
                                                                             {"es8.out2", -1.25},
                                                                             {"es8.out3", 3.0},
                                                                             {"es8.out4", 4.625},
                                                                             {"es8.out5", 0.0},
                                                                             {"es8.out6", 2.5},
                                                                             {"es8.out8", 0.0}})
    setOutputVolts(s, name, volts);   // out 7 carries the ES-5 word: no volts
  return s;
}

// Schema 7 (topology A, design §13): RackBridge on the ES-8 over USB (dev1) with an ES-3 on its ADAT out, the ES-5 on es8
// pair 4, Live on the Clarett; a generic interface on dev2 (Decision 56: "MOTU UltraLite", two outputs at 8.5 V, one
// AC-coupled input at 10 V), offline. A CV instance ("Mod", id 4) holds es3.out2 for CV 1; CV 2 names es9.out1, which is
// not in this studio (an unresolved reference); another instance holds es3.out1. The engine runs foreign and locked.
rackbridge::Studio topologyA()
{
  std::string error;
  const std::optional<rackbridge::Studio> studio = rackbridge::studioFromJson(R"({
    "devices": [{"id": "dev1", "uid": "ES8-UID", "name": "ES-8"}, {"id": "dev2", "uid": "MOTU-UID", "name": "UltraLite-mk5"}],
    "liveDevice": {"uid": "CL-UID", "name": "Clarett 8Pre", "channel": 1},
    "modules": [
      {"id": "es8", "type": "es8", "label": "ES-8", "device": "dev1", "link": "usb", "outs": [1,2,3,4,5,6,7,8], "ins": [1,2,3,4]},
      {"id": "es3", "type": "es3", "label": "ES-3", "device": "dev1", "outs": [9,10,11,12,13,14,15,16], "adatPort": "es8"},
      {"id": "es5", "type": "es5", "label": "ES-5", "host": "es8", "pair": 4},
      {"id": "generic", "type": "generic", "label": "MOTU UltraLite", "device": "dev2", "outs": [1,2], "ins": [1],
       "outVolts": 8.5, "inVolts": 10, "inDc": false}],
    "nextDeviceId": 3})",
                                                                               error);
  if (!studio)
  {
    std::fprintf(stderr, "FAIL: topology A does not read: %s\n", error.c_str());
    std::exit(1);
  }
  return *studio;
}

SnapshotData studioA()
{
  SnapshotData s;
  s.instanceId = 4;
  s.hostSampleRate = 48000;
  s.hostBlockSize = 256;
  s.lastBlockFrames = 256;
  s.instance.role = "cv";
  s.instance.label = "Mod";
  s.instance.cv[0] = {"es3.out2", "pm5", 5.0};
  s.instance.cv[1] = {"es9.out1", "0to5", 5.0};
  s.portErrors = {{"cv2", "es9.out1 — not in this studio"}};
  setStudio(s, topologyA(), "running");
  s.studio.devices[1].status = "offline";
  s.studio.unresolved = {{"es9.out1", "not in this studio"}};
  port(s, "es3.out1").owner = SnapshotData::Owner{2, "Drums é", "clock", "clock"};
  port(s, "es3.out2").owner = SnapshotData::Owner{4, "Mod", "cv", "cv1"};
  SnapshotData::Bridge& b = s.bridge;
  b.state = "running";
  b.device = "ES-8";
  b.sampleRate = 48000;
  b.bufferFrames = 128;
  b.generation = 2;
  b.instances = 2;
  b.clocks = 1;
  b.cycles = 96000;
  b.registryRevision = 5;
  b.foreign = true;
  b.commonDelayMs = 8.833;
  b.deltaMs = 8.667;
  b.liveBlocksHeld = 14;
  b.liveDevice = "Clarett 8Pre";
  b.liveRate = 48000;
  b.liveBufferFrames = 256;
  s.timeline.locks = 1;
  s.timeline.maxBlocksPerCycle = 1;
  s.timeline.tap = {0, 3000};
  s.timeline.liveGeneration = 1;
  s.config.outputTrims = {{"es3.out2", {0.99, 0.0}}, {"es8.out1", {1.005, 0.0005}}};
  s.config.deviceTrimMs = {{"dev1", -1.25}};
  s.config.deviceBufferFrames = {{"dev1", 128}};   // Task 18: the Hardware page's buffer size (Task 15b's key)
  // Phase H: the ES-8's channel names, distinct per direction and channel, so the decoder's positions are checked.
  std::vector<std::string> outNames, inNames;
  for (int c = 1; c <= 16; ++c) outNames.push_back("ES-8 out " + std::to_string(c));
  for (int c = 1; c <= 12; ++c) inNames.push_back("ES-8 in " + std::to_string(c));
  s.devices = {{"ES8-UID", "ES-8", 16, 12, 48000, outNames, inNames}, {"CL-UID", "Clarett 8Pre", 26, 20, 48000, {}, {}}};
  setOutputVolts(s, "es3.out2", -2.5);
  return s;
}

// Schema 7: a foreign engine (topology A) whose Live timeline is held after a dropout of Live's device (one loss,
// corroborated by one break), with a module's stream-latency residual and a device notice; Gate D's timing keys all set.
// A Clock instance ("Clock T", id 5) on es8.out1.
SnapshotData foreign()
{
  SnapshotData s;
  s.instanceId = 5;
  s.hostSampleRate = 48000;
  s.hostBlockSize = 256;
  s.lastBlockFrames = 128;
  s.lastCycleOffset = 128;
  s.instance.label = "Clock T";
  s.instance.labelFollowsTrack = false;
  s.instance.clockPort = "es8.out1";
  setStudio(s, topologyA(), "running");
  s.studio.devices[1].status = "offline";   // T16-4: MOTU-UID is not among the detected devices, as BuildSnapshot says
  port(s, "es8.out1").owner = SnapshotData::Owner{5, "Clock T", "clock", "clock"};
  SnapshotData::Bridge& b = s.bridge;
  b.state = "running";
  b.device = "ES-8";
  b.sampleRate = 48000;
  b.bufferFrames = 64;
  b.generation = 4;
  b.instances = 1;
  b.clocks = 1;
  b.renderOrder = "unknown";
  b.clockActive = true;
  b.cycles = 2880000;
  b.registryRevision = 2;
  b.foreign = true;
  b.commonDelayMs = 6.0;
  b.deltaMs = 5.833;
  b.liveBlocksHeld = 8;
  b.cuts = 1;
  b.cutFenced = 2;
  // Task 15c: that cut was one eligible event (a destination break with nothing newly drained: no discard), and the
  // fence's two drops; the record's totals are the snapshot's dropped (0) and cuts (1).
  b.cutRecord.eligibleCuts = 1;
  b.cutRecord.events = 1;
  b.cutRecord.cutFenced = 2;
  // Task 15c (GD-3): the engine's last restart and its cause (a buffer change of the ES-8: stop, barrier, start).
  b.restarts = {{1, "buffer", "ES-8", "buffer 128 -> 64", 1, 4, "started"}};
  b.liveDevice = "Clarett 8Pre";
  b.liveRate = 48000;
  b.liveBufferFrames = 256;
  b.residuals = {"ES-3: +0.4 ms against ES-8"};
  b.deviceNotices = {"ES-3 is on a drift-corrected sub-device"};
  SnapshotData::Timeline& t = s.timeline;
  t.held = true;
  t.reason = "dropout";
  t.locks = 1;
  t.losses = 1;
  t.maxBlocksPerCycle = 2;
  t.lastLoss = "dropout";
  t.lossesBy.dropout = 1;
  t.tap = {3, 1197};
  t.liveBreaks = 1;
  t.liveGeneration = 2;
  t.liveGaps = 1;
  t.filter = {2, 37, 1, 4, 3, 1, -12.5, "step"};   // Gate D rerun: the tap filter's period (ppm) and its newest line's rule
  s.config.deviceTrimMs = {{"dev1", -1.25}};
  s.devices = {{"ES8-UID", "ES-8", 16, 12, 48000, {}, {}}, {"CL-UID", "Clarett 8Pre", 26, 20, 48000, {}, {}}};
  return s;
}

// T16-4: a config.json whose studio the reader refused (a module of a type this build does not know): the bridge stays
// stopped with the refusal, the page shows the studio's keys as written (studioAsRead) and the recovery draft (the v2
// defaults' studio with the backup's output trims); the ports are those of the defaults the refused config holds.
SnapshotData studioRefused()
{
  SnapshotData s = noDevice();
  std::string error;
  const std::optional<rackbridge::StudioConfig> cfg = rackbridge::studioConfigFromJson(R"({
    "version": 3,
    "devices": [{"id": "dev1", "uid": "ES8-UID", "name": "ES-8"}],
    "liveDevice": {"uid": "CL-UID", "name": "Clarett 8Pre", "channel": 1},
    "modules": [
      {"id": "es8", "type": "es8", "label": "ES-8", "device": "dev1", "link": "usb", "outs": [1,2,3,4,5,6,7,8], "ins": [1,2,3,4]},
      {"id": "md", "type": "esx8md", "label": "ESX-8MD", "host": "es8", "header": 1}],
    "nextDeviceId": 2})",
                                                                                     error);
  if (!cfg || cfg->studioRefused.empty())
  {
    std::fprintf(stderr, "FAIL: the refused studio's config.json %s\n", cfg ? "was not refused" : error.c_str());
    std::exit(1);
  }
  s.studio.json = rackbridge::plugin::studio::shownStudioJson(*cfg);
  s.studio.refused = cfg->studioRefused;
  rackbridge::StudioConfig draft;
  draft.outputTrims = {{"es8.out1", {1.002, 0.001}}};
  s.studio.recovery = rackbridge::plugin::studio::recoveryJson(draft);
  s.bridge.error = "config.json: studio refused: " + cfg->studioRefused;
  s.devices = {clarett()};
  return s;
}

bool readFile(const std::string& path, std::string& out)
{
  std::ifstream f(path, std::ios::binary);
  if (!f)
    return false;
  out.assign(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
  return true;
}

bool check(const std::string& dir, const char* name, const SnapshotData& data, bool write)
{
  const std::string path = dir + "/" + name;
  const std::string got = rackbridge::plugin::snapshotJson(data);
  if (write)
  {
    std::ofstream f(path, std::ios::binary | std::ios::trunc);
    f << got;
    if (!f)
    {
      std::fprintf(stderr, "FAIL %s: could not write\n", path.c_str());
      return false;
    }
    std::printf("wrote %s (%zu bytes)\n", path.c_str(), got.size());
    return true;
  }
  std::string want;
  if (!readFile(path, want))
  {
    std::fprintf(stderr, "FAIL %s: missing (RACKBRIDGE_WRITE_FIXTURES=1 writes it)\n", path.c_str());
    return false;
  }
  if (got == want)
  {
    std::printf("ok   %s (%zu bytes)\n", name, got.size());
    return true;
  }
  size_t i = 0;
  while (i < got.size() && i < want.size() && got[i] == want[i])
    ++i;
  const size_t from = i > 40 ? i - 40 : 0;
  std::fprintf(stderr, "FAIL %s: snapshotJson() differs from the fixture at byte %zu\n  fixture: ...%s\n  plug-in: ...%s\n",
               name, i, want.substr(from, 100).c_str(), got.substr(from, 100).c_str());
  return false;
}

}  // namespace

int main(int argc, char** argv)
{
  if (argc < 2 || argc > 3 || (argc == 3 && std::strcmp(argv[2], "--write") != 0))
  {
    std::fprintf(stderr, "usage: %s <fixture dir> [--write]\n", argv[0]);
    return 2;
  }
  const std::string dir = argv[1];
  const bool write = argc == 3;
  bool ok = check(dir, "snapshot-running.json", running(), write);
  ok = check(dir, "snapshot-no-device.json", noDevice(), write) && ok;
  ok = check(dir, "snapshot-calibration.json", calibrationResult(), write) && ok;
  ok = check(dir, "snapshot-listen.json", calibrationListen(), write) && ok;
  ok = check(dir, "snapshot-capture-failed.json", calibrationCaptureFailed(), write) && ok;
  ok = check(dir, "snapshot-routes.json", routesDenied(), write) && ok;
  ok = check(dir, "snapshot-inputs-failed.json", inputsFailed(), write) && ok;
  ok = check(dir, "snapshot-modulators.json", modulators(), write) && ok;
  ok = check(dir, "snapshot-studio-a.json", studioA(), write) && ok;
  ok = check(dir, "snapshot-foreign.json", foreign(), write) && ok;
  ok = check(dir, "snapshot-studio-refused.json", studioRefused(), write) && ok;
  return ok ? 0 : 1;
}
