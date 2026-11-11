#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "doctest/doctest.h"
#include "calibration_commands.h"

using nlohmann::json;
using rackbridge::PortId;
using rackbridge::V01Port;
using namespace rackbridge::plugin::cal;
using Input = rackbridge::plugin::SnapshotData::Calibration::Input;

namespace {
json parse(const char* text) { return json::parse(text); }
PortId out(int i) { return {V01Port::Es8Out, uint8_t(i)}; }
rackbridge::PortRef outName(int i) { return "es8.out" + std::to_string(i); }
using rackbridge::PortRef;

OpenFacts ready() {
  OpenFacts f;
  f.instanceId = 4;
  f.voiceRole = true;
  f.voices = 2;
  f.voice = 1;
  f.bridgeRunning = true;
  f.pitchClaimed = true;
  return f;
}
}  // namespace

TEST_CASE("calibration commands: payloads") {
  std::string e;
  CHECK(parseOpen(parse(R"({"voice":3})"), e) == 3);
  for (const char* bad : {R"({})", R"({"voice":0})", R"({"voice":5})", R"({"voice":1.5})", R"({"voice":"1"})"}) {
    e.clear();
    CHECK_FALSE(parseOpen(parse(bad), e));
    CHECK(e == "openCalibration: \"voice\" must be an integer 1-4");
  }

  const auto l = parseListen(parse(R"({"deviceUID":"ES-8:uid","channel":2})"), e);
  REQUIRE(l);
  CHECK(l->uid == "ES-8:uid");
  CHECK(l->channel == 2);
  CHECK_FALSE(parseListen(parse(R"({"deviceUID":"","channel":2})"), e));
  CHECK(e == "setListenInput: \"deviceUID\" must be a non-empty string");
  CHECK_FALSE(parseListen(parse(R"({"deviceUID":"x","channel":0})"), e));
  CHECK(e == "setListenInput: \"channel\" must be an integer 1-256");
  CHECK_FALSE(parseListen(parse(R"({"deviceUID":"x","channel":257})"), e));
  e.clear();
  CHECK_FALSE(parseListen(parse(R"({"deviceUID":"x"})"), e));
  CHECK(e == "setListenInput: \"channel\" must be an integer 1-256");
  CHECK_FALSE(parseListen(parse(R"({"deviceUID":5,"channel":1})"), e));
  CHECK(e == "setListenInput: \"deviceUID\" must be a non-empty string");

  const auto s = parseStart(parse(R"({"name":"VCO","a4":442,"lo":-3.5,"hi":6})"), e);
  REQUIRE(s);
  CHECK(s->name == "VCO");
  CHECK(s->a4 == 442.0);
  CHECK(s->lo == -3.5);
  CHECK(s->hi == 6.0);
  CHECK_FALSE(parseStart(parse(R"({"a4":440,"lo":-4,"hi":7.5})"), e));
  CHECK(e == "startCalibration: \"name\" must be a string");
  CHECK_FALSE(parseStart(parse(R"({"name":"VCO","a4":"440","lo":-4,"hi":7.5})"), e));
  CHECK(e == "startCalibration: \"a4\", \"lo\" and \"hi\" must be finite numbers");
  CHECK_FALSE(parseStart(parse(R"({"name":"VCO","a4":440,"lo":-4})"), e));

  const auto saved = parseSave(parse(R"({"use":true})"), e);
  REQUIRE(saved);
  CHECK(saved->use);
  CHECK_FALSE(saved->name);   // the name Start was given
  const auto renamed = parseSave(parse(R"({"use":false,"name":"VCO 2"})"), e);
  REQUIRE(renamed);
  CHECK_FALSE(renamed->use);
  CHECK(renamed->name == "VCO 2");
  const auto nulled = parseSave(parse(R"({"use":true,"name":null})"), e);
  REQUIRE(nulled);
  CHECK_FALSE(nulled->name);
  CHECK_FALSE(parseSave(parse(R"({"use":1})"), e));
  CHECK(e == "saveCalibration: \"use\" must be a boolean");
  e.clear();
  CHECK_FALSE(parseSave(parse(R"({"use":"true"})"), e));
  CHECK(e == "saveCalibration: \"use\" must be a boolean");
  CHECK_FALSE(parseSave(parse(R"({"use":true,"name":5})"), e));
  CHECK(e == "saveCalibration: \"name\" must be a string or null");

  const auto none = parseSelect(parse(R"({"name":null})"), e);
  REQUIRE(none);
  CHECK_FALSE(*none);
  const auto named = parseSelect(parse(R"({"name":"A"})"), e);
  REQUIRE(named);
  CHECK(**named == "A");
  CHECK_FALSE(parseSelect(parse(R"({})"), e));
  CHECK(e == "selectCalibration: \"name\" must be a string or null");
  e.clear();
  CHECK_FALSE(parseSelect(parse(R"({"name":5})"), e));
  CHECK(e == "selectCalibration: \"name\" must be a string or null");

  // A payload that is not an object (HandleCommand parses any JSON value): refused, never thrown.
  for (const char* notObject : {"[]", "null", "3", R"("voice")"}) {
    const json j = parse(notObject);
    CHECK_FALSE(parseOpen(j, e));
    CHECK_FALSE(parseListen(j, e));
    CHECK_FALSE(parseStart(j, e));
    CHECK_FALSE(parseSave(j, e));
    CHECK_FALSE(parseSelect(j, e));
  }
}

TEST_CASE("calibration commands: openCalibration's refusals, first failing check first") {
  CHECK(openRefusal(ready()) == "");
  {
    // Every check failing at once, then cleared one at a time in order: each step shows the next check's text (the
    // editor's captions, VoiceCalibration.button, follow this order).
    OpenFacts f;
    f.noDevice = true;
    f.instanceId = 0;
    f.voiceRole = false;
    f.voices = 1;
    f.voice = 2;
    f.bridgeRunning = false;
    f.active = false;
    f.pitchClaimed = false;
    f.sweepingVoice = 2;
    f.holder = Hold{9, 3, "Bass"};
    f.settled = false;
    CHECK(openRefusal(f) == "device disabled");
    f.noDevice = false;
    CHECK(openRefusal(f) == "no instance slot");
    f.instanceId = 4;
    CHECK(openRefusal(f) == "the role is not Voice");
    f.voiceRole = true;
    CHECK(openRefusal(f) == "voice 2 is not active");
    f.voices = 2;
    CHECK(openRefusal(f) == "bridge stopped");
    f.bridgeRunning = true;
    CHECK(openRefusal(f) == "the instance is deactivated, bypassed or rendering offline");
    f.active = true;
    CHECK(openRefusal(f) == "set a pitch port first");
    f.pitchClaimed = true;
    CHECK(openRefusal(f) == "voice 2 is calibrating");   // the swept voice itself (Task 13's caption agrees)
    f.sweepingVoice = 0;
    CHECK(openRefusal(f) == "voice 3 of 'Bass' is calibrating");
    f.holder.reset();
    CHECK(openRefusal(f) == "the ports are being updated; try again");   // OnIdle's pass or generation pending
    f.settled = true;
    CHECK(openRefusal(f) == "");
  }
  OpenFacts f = ready();
  f.noDevice = true;
  f.instanceId = 0;
  CHECK(openRefusal(f) == "device disabled");   // RACKBRIDGE_NO_DEVICE wins over everything
  f = ready();
  f.instanceId = 0;
  CHECK(openRefusal(f) == "no instance slot");
  f = ready();
  f.voiceRole = false;
  CHECK(openRefusal(f) == "the role is not Voice");
  f = ready();
  f.voice = 3;
  CHECK(openRefusal(f) == "voice 3 is not active");
  f = ready();
  f.bridgeRunning = false;
  f.pitchClaimed = false;
  CHECK(openRefusal(f) == "bridge stopped");
  f = ready();
  f.active = false;
  f.pitchClaimed = false;
  CHECK(openRefusal(f) == "the instance is deactivated, bypassed or rendering offline");   // design §13: no run while suspended
  f = ready();
  f.pitchClaimed = false;
  CHECK(openRefusal(f) == "set a pitch port first");
  f = ready();
  f.sweepingVoice = 2;
  CHECK(openRefusal(f) == "voice 2 is calibrating");
  f = ready();
  f.holder = Hold{9, 2, "Bass"};
  CHECK(openRefusal(f) == "voice 2 of 'Bass' is calibrating");
  f.holder = Hold{4, 2, "Lead"};   // our own hold (the panel on another voice, listening): we may take it again
  CHECK(openRefusal(f) == "");
  f.holder = Hold{4, 0, "Lead"};   // M4: our own input trim run holds it: not taken over
  CHECK(openRefusal(f) == "'Lead' is trimming an input");
  f.holder = Hold{9, 0, "Bass"};
  CHECK(openRefusal(f) == "'Bass' is trimming an input");
}

TEST_CASE("calibration commands: the listen input must be one the panel listed") {
  const std::vector<Input> inputs = {{"ES-8", "ES-8:uid", {"In 1", "In 2", "In 3", "In 4"}}};
  CHECK(listenRefusal(inputs, {"ES-8:uid", 4}) == "");
  CHECK(listenRefusal(inputs, {"ES-8:uid", 5}) == "channel 5 is not an input of ES-8");
  CHECK(listenRefusal(inputs, {"gone", 1}) == "no input device \"gone\" (reopen the panel to list the inputs again)");
}

TEST_CASE("calibration commands: the run check aborts on a role change and on any change of the voice's pitch port") {
  CHECK(runCheck(true, 2, 1, out(1), out(1), out(1)) == nullptr);
  CHECK(std::string(runCheck(false, 2, 1, out(1), out(1), out(1))) == kRoleChanged);
  CHECK(std::string(runCheck(true, 1, 2, out(1), out(1), out(1))) == kPortLost);          // Voices lowered below it
  CHECK(std::string(runCheck(true, 2, 1, out(2), out(1), out(1))) == kPortLost);          // setPort or a state load
  CHECK(std::string(runCheck(true, 2, 1, std::nullopt, out(1), out(1))) == kPortLost);
  CHECK(std::string(runCheck(true, 2, 1, out(1), std::nullopt, out(1))) == kPortLost);    // the claim was lost
}

TEST_CASE("calibration commands: a role, voice-port or voice-count edit moves the epoch at the edit, even one undone before the next pass") {
  // RackBridge's setRole, setPort and setVoice bump the run's epoch with these causes as they change the value: an edit undone
  // before the next ports pass (which then sees the state it began with) still ends a run. Arming Output-trim Test
  // is neither (it reaches ApplyPorts only, whose rule ignores the "test" claim: the lease book's case).
  using rackbridge::Role;
  uint64_t epoch = 7;
  const uint64_t recorded = epoch;   // TakeCalibration's
  Role role = Role::Voice;
  for (const Role next : {Role::Clock, Role::Voice}) {
    if (roleEditCause(role, next))
      ++epoch;
    role = next;
  }
  CHECK(epoch == recorded + 2);      // Voice -> Clock -> Voice: the run ends at its next check
  CHECK(std::string(roleEditCause(Role::Voice, Role::Cv)) == kRoleChanged);
  CHECK(roleEditCause(Role::Voice, Role::Voice) == nullptr);   // setRole to the role it has
  PortRef pitch = outName(1);   // M7: the state's names
  for (const PortRef& next : {outName(2), outName(1)}) {
    if (portEditCause("pitch1", pitch, next, 1))
      ++epoch;
    pitch = next;
  }
  CHECK(epoch == recorded + 4);      // pitch1 out 1 -> out 2 -> out 1
  CHECK(std::string(portEditCause("pitch1", outName(1), outName(2), 1)) == kPortLost);           // the calibrated voice's own pitch port
  CHECK(std::string(portEditCause("gate1", outName(1), PortRef(), 1)) == kVoicesChanged);  // its gate: the pitch port is unchanged
  CHECK(std::string(portEditCause("pitch2", outName(1), outName(2), 1)) == kVoicesChanged);       // another voice's port
  CHECK(std::string(portEditCause("gate4", outName(1), PortRef(), 1)) == kVoicesChanged);
  CHECK(std::string(portEditCause("velocity", PortRef(), outName(5), 2)) == kVoicesChanged);
  CHECK(std::string(portEditCause("mod", outName(5), outName(6), 2)) == kVoicesChanged);
  CHECK(portEditCause("pitch1", outName(1), outName(1), 1) == nullptr);   // the same port again
  for (const char* other : {"clock", "run", "reset", "cv1", "cv8", "test", "pitch5", "pitch0", "gate", "pitch12"})
    CHECK(portEditCause(other, outName(1), outName(2), 1) == nullptr);
  CHECK(voicePortSignal("pitch4"));
  CHECK(voicePortSignal("gate1"));
  CHECK(voicePortSignal("aux2"));   // M5: a voice's Aux port, like velocity and mod
  CHECK(std::string(portEditCause("aux1", PortRef(), outName(5), 1)) == kVoicesChanged);
  CHECK_FALSE(voicePortSignal("aux5"));
  CHECK_FALSE(voicePortSignal("pitch"));
  int voices = 2;   // a run on voice 2
  for (const int next : {1, 2}) {
    if (voiceCountEditCause(voices, next, 2))
      ++epoch;
    voices = next;
  }
  CHECK(epoch == recorded + 6);      // Voices 2 -> 1 -> 2: voice 2 was inactive in between (Codex round 4)
  CHECK(std::string(voiceCountEditCause(2, 1, 2)) == kPortLost);       // lowered below the calibrated voice
  CHECK(std::string(voiceCountEditCause(1, 2, 1)) == kVoicesChanged);  // raised: voice 1's own pitch port is untouched
  CHECK(std::string(voiceCountEditCause(4, 3, 1)) == kVoicesChanged);  // lowered, voice 1 still active
  CHECK(voiceCountEditCause(2, 2, 2) == nullptr);   // the count it has (a setVoice that changes the mode or legato only)
}

TEST_CASE("calibration commands: an accepted Start is a sweep from its acceptance until main sees it end") {
  // A held panel listening, its calibrator still reading listen: no sweep yet.
  SweepFacts f;
  f.calibrator = true;
  f.held = true;
  CHECK_FALSE(sweepActive(f));
  CHECK(std::string(shownPhase(false, "listen", sweepActive(f))) == "listen");
  // Start accepted (mCal.name set), the worker still finishing its listen window: the calibrator reads listen, the
  // sweep is active already. Cancel goes through, openCalibration refuses every voice, and the snapshot says scout.
  f.accepted = true;
  CHECK(sweepActive(f));
  CHECK(std::string(shownPhase(false, "listen", sweepActive(f))) == "scout");
  OpenFacts o = ready();
  o.voice = 2;
  o.sweepingVoice = sweepActive(f) ? 1 : 0;
  CHECK(openRefusal(o) == "voice 1 is calibrating");
  CHECK(std::string(shownPhase(false, "scout", sweepActive(f))) == "scout");
  CHECK(std::string(shownPhase(false, "fine", sweepActive(f))) == "fine");
  // The worker's loop is over, its hop to OnCalibrationOver not run yet: still active (Cancel ends it; the snapshot
  // shows the calibrator's own end).
  CHECK(std::string(shownPhase(false, "result", sweepActive(f))) == "result");
  CHECK(std::string(shownPhase(false, "aborted", sweepActive(f))) == "aborted");
  // Main took the Result, or the run ended with a reason (held is gone too): no sweep; the panel can be replaced.
  SweepFacts r = f;
  r.result = true;
  CHECK_FALSE(sweepActive(r));
  SweepFacts a = f;
  a.aborted = true;
  a.held = false;
  CHECK_FALSE(sweepActive(a));
  CHECK(std::string(shownPhase(true, "listen", sweepActive(a))) == "aborted");
  // No calibrator (a listen that failed to start, or none yet): idle, never a sweep.
  SweepFacts none = f;
  none.calibrator = false;
  CHECK_FALSE(sweepActive(none));
  CHECK(std::string(shownPhase(false, nullptr, sweepActive(none))) == "idle");
}

TEST_CASE("calibration commands: Start needs a steady or a clipping tone") {
  CHECK(listenAllowsStart("steady"));
  CHECK(listenAllowsStart("clipping"));
  CHECK_FALSE(listenAllowsStart("unsteady"));
  CHECK_FALSE(listenAllowsStart("silent"));
  CHECK_FALSE(listenAllowsStart(""));
}

TEST_CASE("calibration commands: the microphone decision from AVAuthorizationStatus") {
  CHECK(micAction(0) == MicAction::Ask);
  CHECK(micAction(1) == MicAction::Refuse);
  CHECK(micAction(2) == MicAction::Refuse);
  CHECK(micAction(3) == MicAction::Start);
  CHECK(micAction(4) == MicAction::Refuse);
  CHECK(micAction(-1) == MicAction::Refuse);
}

TEST_CASE("calibration commands: curves, thinning, the date and the output name") {
  CHECK(linearCents(0.0, 261.6255653005986, 440.0) == doctest::Approx(0.0).epsilon(1e-9));
  CHECK(linearCents(1.0, 523.2511306011972, 440.0) == doctest::Approx(0.0).epsilon(1e-9));
  CHECK(linearCents(0.0, 261.6255653005986 * std::pow(2.0, 10.0 / 1200.0), 440.0) == doctest::Approx(10.0));
  CHECK(linearCents(0.0, 261.6255653005986, 442.0) == doctest::Approx(-1200.0 * std::log2(442.0 / 440.0)));

  std::vector<std::pair<double, double>> p;
  for (int i = 0; i < 217; ++i) p.emplace_back(-9.0 + i / 12.0, double(i));
  const auto t = thinPoints(p, kMaxCurvePoints);
  REQUIRE(t.size() == 140);
  CHECK(t.front() == p.front());
  CHECK(t.back() == p.back());
  for (size_t i = 1; i < t.size(); ++i) CHECK(t[i].first > t[i - 1].first);
  CHECK(thinPoints({{1, 2}, {3, 4}}, 140).size() == 2);
  CHECK(thinPoints(p, 1) == std::vector<std::pair<double, double>>{p.back()});
  CHECK(thinPoints(p, 0).empty());

  const auto c = sidecarCurve({{0.0, 261.6255653005986}, {1.0, 0.0}, {2.0, 1046.5022612023945}}, 440.0);
  REQUIRE(c.size() == 2);   // the 0 Hz point is skipped
  CHECK(c[1].first == 2.0);
  CHECK(c[1].second == doctest::Approx(0.0).epsilon(1e-9));

  std::tm tm{};
  tm.tm_year = 126;
  tm.tm_mon = 9;
  tm.tm_mday = 29;
  tm.tm_hour = 14;
  tm.tm_min = 5;
  tm.tm_sec = 9;
  CHECK(sidecarDate(tm) == "2026-10-29T14:05:09");
  CHECK(outputPortName(3) == "es8.out3");
  CHECK_FALSE(outputPortName(0));
  CHECK_FALSE(outputPortName(9));
  CHECK(holderText(2, "Bass") == "voice 2 of 'Bass' is calibrating");
  CHECK(holderText(0, "Bass") == "'Bass' is trimming an input");   // M4: voice 0 is an input trim run
  // tryBeginCalibration's refusal: a holder, or none (the slot is not live: no holder is filled in).
  CHECK(beginRefusal(Hold{4, 0, "Lead"}) == "'Lead' is trimming an input");
  CHECK(beginRefusal(Hold{4, 2, "Bass"}) == "voice 2 of 'Bass' is calibrating");
  CHECK(beginRefusal(Hold{}) == "no instance slot");
  // The codes the editor maps to text (CalibrationText.error in UI/Core): renamed here, renamed there.
  CHECK(std::string(kPermissionDenied) == "permissionDenied");
  CHECK(std::string(kCaptureFailed) == "captureFailed");
  CHECK(std::string(kDeviceRestarted) == "deviceRestarted");
  CHECK(std::string(kBridgeStopped) == "bridgeStopped");
  CHECK(std::string(kPortLost) == "portLost");
  CHECK(std::string(kVoicesChanged) == "voicesChanged");
  CHECK(std::string(kRoleChanged) == "roleChanged");
  CHECK(std::string(kRenderedOffline) == "renderedOffline");
  CHECK(std::string(kSuspended) == "suspended");
  CHECK(std::string(kStateLoaded) == "stateLoaded");
}

TEST_CASE("calibration commands (M7 Task 17a): a 12-bit output is no calibration target; any input channel may listen") {
  // Design §10: the calibrator drives a level port; a Cv12 port (an ESX-8CV output, 12-bit, updated every 24 samples)
  // is refused after the pitch claim and before the holder checks.
  OpenFacts f = ready();
  f.pitchCv12 = "esx8cv.out3";
  CHECK(openRefusal(f) == "esx8cv.out3 is a 12-bit output: it cannot be calibrated");
  f.pitchClaimed = false;
  CHECK(openRefusal(f) == "set a pitch port first");
  f = ready();
  f.pitchCv12 = "esx8cv.out3";
  f.bridgeRunning = false;
  CHECK(openRefusal(f) == "bridge stopped");
  // Decision 56 (design §4.5, §10): the listen input is any CoreAudio input channel by device UID. The studio may map
  // MOTU-UID's channel 1 to an AC-coupled generic input (unavailable as a route source or trim input): the listen check
  // never reads the studio, so it is accepted (a VCO's audio passes AC coupling).
  const std::vector<Input> inputs = {{"UltraLite-mk5", "MOTU-UID", {"Mic 1", "Mic 2"}}};
  CHECK(listenRefusal(inputs, {"MOTU-UID", 1}) == "");
}
