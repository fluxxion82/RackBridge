// Tests of the hardware test host's pure part (hil_case.h). Built and run by run_rb_hil.sh build, under ASan and
// UBSan like tests/lease_book_test.cpp. No plug-in, bridge or device.
#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "doctest/doctest.h"
#include "hil_case.h"
#include <cstring>

using namespace rackbridge::hil;
using json = nlohmann::json;

namespace {
int32_t i32At(const std::vector<uint8_t>& b, size_t at) {
  int32_t v = 0;
  std::memcpy(&v, b.data() + at, 4);
  return v;
}
double f64At(const std::vector<uint8_t>& b, size_t at) {
  double v = 0;
  std::memcpy(&v, b.data() + at, 8);
  return v;
}
}  // namespace

TEST_CASE("buildEnvelope: version, little-endian length, payload, 13 doubles, bypass word") {
  const std::string payload = "{\"role\":\"cv\"}";
  std::array<double, kOwnParams> plain{};
  for (int i = 0; i < kOwnParams; ++i) plain[size_t(i)] = kDefaults[i] + 0.5 * i;
  const auto b = buildEnvelope(payload, plain);
  REQUIRE(b.size() == 1 + 4 + payload.size() + 8 * kOwnParams + 4);
  CHECK(b[0] == 2);
  CHECK(b[1] == uint8_t(payload.size()));   // little-endian: the low byte first
  CHECK(b[2] == 0);
  CHECK(b[3] == 0);
  CHECK(b[4] == 0);
  CHECK(i32At(b, 1) == int32_t(payload.size()));
  CHECK(std::string(b.begin() + 5, b.begin() + 5 + long(payload.size())) == payload);
  for (int i = 0; i < kOwnParams; ++i) CHECK(f64At(b, 5 + payload.size() + 8 * size_t(i)) == plain[size_t(i)]);
  CHECK(i32At(b, b.size() - 4) == 0);
}

TEST_CASE("buildEnvelope: a long payload's length spans the bytes") {
  const std::string payload(300, 'x');
  const auto b = buildEnvelope(payload, {});
  CHECK(b[1] == 0x2C);   // 300 = 0x012C
  CHECK(b[2] == 0x01);
  CHECK(i32At(b, 1) == 300);
}

TEST_CASE("labelledPayload: forces the label, pins it, keeps the rest") {
  std::string err;
  const json env = json::parse(R"({"version":2,"role":"voice","label":"Keys","labelFollowsTrack":true,"voice":{"voices":1}})");
  const auto p = labelledPayload(env, "hil-42", err);
  REQUIRE(p.has_value());
  const json j = json::parse(*p);
  CHECK(j["label"] == "hil-42");
  CHECK(j["labelFollowsTrack"] == false);
  CHECK(j["role"] == "voice");
  CHECK(j["version"] == 2);
  CHECK(j["voice"]["voices"] == 1);
  const auto q = labelledPayload(json::parse(R"({"role":"cv"})"), "hil-1", err);
  REQUIRE(q.has_value());
  CHECK(json::parse(*q)["labelFollowsTrack"] == false);
}

TEST_CASE("labelledPayload: refuses a non-object and an object without a role") {
  std::string err;
  CHECK_FALSE(labelledPayload(json::array(), "hil-1", err).has_value());
  CHECK_FALSE(err.empty());
  err.clear();
  CHECK_FALSE(labelledPayload(json::object(), "hil-1", err).has_value());
  CHECK(err.find("role") != std::string::npos);
  CHECK_FALSE(labelledPayload(json("voice"), "hil-1", err).has_value());
}

// ---- Task 3: the case file and its timeline ----

namespace {
const char* kBase = R"({"name":"t","envelope":{"version":2,"role":"voice"},"duration_ms":1000,"timeline":[%s]})";
std::string withTimeline(const std::string& entries) {
  char buf[4096];
  std::snprintf(buf, sizeof buf, kBase, entries.c_str());
  return buf;
}
// The error parseCase gives, or "" when it accepts the text.
std::string refusal(const std::string& text) {
  std::string err;
  return parseCase(text, 44100, err) ? std::string() : err;
}
}  // namespace

TEST_CASE("parseCase: the plan's example") {
  const std::string text = R"({
    "name": "pitch-linear",
    "envelope": {"version": 2, "role": "voice", "voice": {"voices": 1, "mode": "mono",
                 "slots": [{"pitchPort": "es8.out1", "gatePort": "es5.gate1", "table": ""}]}},
    "params": {"2": 0, "4": 2},
    "transport": {"playing": false, "tempo": 120, "ppq": 0},
    "timeline": [
      {"t_ms": 100, "midi": [144, 60, 100]},
      {"t_ms": 400, "mark": "n60", "wait": true},
      {"t_ms": 500, "param": {"id": 3, "value": 50}},
      {"t_ms": 600, "transport": {"playing": true, "tempo": 120, "ppq": 0}},
      {"t_ms": 700, "state": {"version": 2, "role": "cv", "cv": {"slots": [{"port": "es8.out1", "range": "pm5", "slewMs": 0}]}}},
      {"t_ms": 900, "mark": "end"}
    ],
    "duration_ms": 1200, "checks": [], "scope": {}, "needs": ["ch1"]
  })";
  std::string err;
  const auto c = parseCase(text, 44100, err);
  REQUIRE_MESSAGE(c.has_value(), err);
  CHECK(c->name == "pitch-linear");
  CHECK(c->envelope["role"] == "voice");
  CHECK(c->params.size() == 2);
  CHECK(c->params.at(4) == 2);
  CHECK_FALSE(c->playing);
  CHECK(c->tempo == 120);
  CHECK(c->durationSamples == 52920);
  REQUIRE(c->timeline.size() == 6);
  const auto& t = c->timeline;
  CHECK(t[0].kind == Kind::NoteOn);
  CHECK(t[0].sample == 4410);
  CHECK(t[0].d1 == 60);
  CHECK(t[0].nbytes == 3);
  CHECK(t[1].kind == Kind::Mark);
  CHECK(t[1].label == "n60");
  CHECK(t[1].wait);
  CHECK(t[2].kind == Kind::Param);
  CHECK(t[2].paramId == 3);
  CHECK(t[2].norm == 50);   // the plain value until rb_hil converts it
  CHECK(t[2].plain == 50);
  CHECK(t[3].kind == Kind::Transport);
  CHECK(t[3].playing);
  CHECK(t[4].kind == Kind::State);
  CHECK(nlohmann::json::parse(t[4].payload)["role"] == "cv");
  CHECK_FALSE(t[5].wait);
  for (int i = 0; i < 6; ++i) CHECK(t[size_t(i)].index == i);
}

TEST_CASE("parseCase: defaults") {
  std::string err;
  const auto c = parseCase(R"({"name":"a-1","envelope":{"role":"cv"},"duration_ms":10})", 48000, err);
  REQUIRE_MESSAGE(c.has_value(), err);
  CHECK(c->timeline.empty());
  CHECK_FALSE(c->playing);
  CHECK(c->tempo == 120);
  CHECK(c->ppq == 0);
  CHECK(c->durationSamples == 480);
}

TEST_CASE("parseCase: the case-level rules") {
  CHECK(refusal("[]") != "");
  CHECK(refusal(R"({"name":"Bad Name","envelope":{"role":"cv"},"duration_ms":10})").find("name") != std::string::npos);
  CHECK(refusal(R"({"name":"","envelope":{"role":"cv"},"duration_ms":10})").find("name") != std::string::npos);
  CHECK(refusal(R"({"name":"a","envelope":{"version":2},"duration_ms":10})").find("role") != std::string::npos);
  CHECK(refusal(R"({"name":"a","envelope":[],"duration_ms":10})").find("envelope") != std::string::npos);
  CHECK(refusal(R"({"name":"a","envelope":{"role":"cv"},"params":{"13":1},"duration_ms":10})").find("params") != std::string::npos);
  CHECK(refusal(R"({"name":"a","envelope":{"role":"cv"},"params":{"x":1},"duration_ms":10})").find("params") != std::string::npos);
  CHECK(refusal(R"({"name":"a","envelope":{"role":"cv"},"params":{"2":"1"},"duration_ms":10})").find("params") != std::string::npos);
  CHECK(refusal(R"({"name":"a","envelope":{"role":"cv"}})").find("duration_ms") != std::string::npos);
  CHECK(refusal(R"({"name":"a","envelope":{"role":"cv"},"duration_ms":-1})").find("duration_ms") != std::string::npos);
  CHECK(refusal(R"({"name":"a","envelope":{"role":"cv"},"duration_ms":10,"timeline":{}})").find("timeline") != std::string::npos);
}

TEST_CASE("parseCase: each timeline rule is refused with the entry index") {
  auto entryErr = [](const std::string& entries, int index) {
    const std::string e = refusal(withTimeline(entries));
    const bool named = e.find("entry " + std::to_string(index)) != std::string::npos;
    if (!named) MESSAGE("error was: " << e);
    return named;
  };
  CHECK(entryErr(R"({"t_ms":1,"mark":"a"},{"t_ms":0,"mark":"b"})", 1));               // decreasing
  CHECK(entryErr(R"({"t_ms":-1,"mark":"a"})", 0));                                    // negative
  CHECK(entryErr(R"({"t_ms":1001,"mark":"a"})", 0));                                  // past duration_ms
  CHECK(entryErr(R"({"mark":"a"})", 0));                                              // no t_ms
  CHECK(entryErr(R"({"t_ms":"1","mark":"a"})", 0));                                   // not a number
  CHECK(entryErr(R"({"t_ms":1})", 0));                                                // no kind
  CHECK(entryErr(R"({"t_ms":1,"mark":"a","midi":[144,60,1]})", 0));                   // two kinds
  CHECK(entryErr(R"({"t_ms":1,"midi":[144,60]})", 0));                                // short note on
  CHECK(entryErr(R"({"t_ms":1,"midi":[208]})", 0));                                   // one byte
  CHECK(entryErr(R"({"t_ms":1,"midi":[145,60,1]})", 0));                              // channel 1
  CHECK(entryErr(R"({"t_ms":1,"midi":[192,1]})", 0));                                 // program change
  CHECK(entryErr(R"({"t_ms":1,"midi":[144,128,1]})", 0));                             // data byte > 127
  CHECK(entryErr(R"({"t_ms":1,"param":{"id":13,"value":1}})", 0));                    // CC/bend go through midi
  CHECK(entryErr(R"({"t_ms":1,"param":{"id":3}})", 0));                               // no value
  CHECK(entryErr(R"({"t_ms":1,"state":{"version":2}})", 0));                          // state without a role
  CHECK(entryErr(R"({"t_ms":1,"state":[]})", 0));
  CHECK(entryErr(R"({"t_ms":1,"mark":"a b"})", 0));                                   // label characters
  CHECK(entryErr(R"({"t_ms":1,"mark":"a"},{"t_ms":2,"mark":"a"})", 1));               // duplicate label
  CHECK(entryErr(R"({"t_ms":1,"mark":"a","wait":1})", 0));                            // wait not a bool
  CHECK(entryErr(R"({"t_ms":1,"midi":[144,60,1],"wait":true})", 0));                  // wait on a non-mark
  CHECK(entryErr(R"({"t_ms":1,"transport":{"playing":"yes"}})", 0));
  CHECK(entryErr(R"({"t_ms":1,"transport":{"playing":true,"tempo":0}})", 0));
  CHECK(refusal(withTimeline(R"({"t_ms":1,"mark":"a"},{"t_ms":1,"mark":"b.c_D-9"},{"t_ms":1000,"mark":"z"})")) == "");
}

TEST_CASE("msToSample") {
  CHECK(msToSample(100, 44100) == 4410);
  CHECK(msToSample(0, 48000) == 0);
  CHECK(msToSample(1, 44100) == 44);   // 44.1 rounds to 44
  CHECK(msToSample(0.5, 44100) == 22); // 22.05
}

TEST_CASE("midiEntry: the VST3 mapping survives iPlug2's conversions") {
  for (int v = 1; v <= 127; ++v) {
    const uint8_t on[3] = {0x90, 60, uint8_t(v)};
    const Entry e = midiEntry(on, 3, 7);
    REQUIRE(e.kind == Kind::NoteOn);
    CHECK(e.sample == 7);
    const float vel = float(e.norm);                     // Event::noteOn.velocity is a float
    CHECK(int(vel * 127) == v);                          // MakeNoteOnMsg(pitch, velocity * 127, ...)
    CHECK(e.norm <= 1.0);
  }
  const uint8_t off0[3] = {0x90, 60, 0};
  CHECK(midiEntry(off0, 3, 0).kind == Kind::NoteOff);    // note on with velocity 0
  const uint8_t off[3] = {0x80, 61, 64};
  CHECK(midiEntry(off, 3, 0).kind == Kind::NoteOff);
  CHECK(midiEntry(off, 3, 0).d1 == 61);
  const uint8_t pp[3] = {0xA0, 60, 99};
  const Entry ppe = midiEntry(pp, 3, 0);
  CHECK(ppe.kind == Kind::PolyPressure);
  CHECK(int(float(ppe.norm) * 127.) == 99);
  for (int v = 0; v <= 127; ++v) {
    const uint8_t cc[3] = {0xB0, 64, uint8_t(v)};
    const Entry e = midiEntry(cc, 3, 0);
    REQUIRE(e.kind == Kind::Param);
    CHECK(e.paramId == 65538 + 64);
    CHECK(int(e.norm * 127.0) == v);                     // MakeControlChangeMsg: (int)(value * 127.0)
    const uint8_t at[2] = {0xD0, uint8_t(v)};
    const Entry a = midiEntry(at, 2, 0);
    CHECK(a.paramId == 65538 + 128);
    CHECK(int(a.norm * 127.) == v);                      // MakeChannelATMsg((int)(value * 127.), ...)
  }
  for (int b14 : {0, 1, 8191, 8192, 8193, 16383}) {
    const uint8_t bend[3] = {0xE0, uint8_t(b14 & 0x7F), uint8_t(b14 >> 7)};
    const Entry e = midiEntry(bend, 3, 0);
    CHECK(e.paramId == 65538 + 129);
    const int back = std::min(std::max(8192 + int((e.norm * 2. - 1.) * 8192.0), 0), 16383);   // MakePitchWheelMsg
    CHECK(back == b14);
  }
  CHECK(midiEntry(off, 3, 0).nbytes == 3);
}

// ---- Task 4: expected claims, snapshot lines, readiness ----

namespace {
// The shape of tests/RackBridgeUICoreTests/Fixtures/snapshot-running.json, trimmed to what readiness reads, for
// instance 7 holding pitch1 on es8.out1 and gate1 on es5.gate1.
json runningSnapshot() {
  return json::parse(R"({
    "schema": 2, "instanceId": 7,
    "instance": {"role": "voice", "label": "hil-42", "labelFollowsTrack": false},
    "bridge": {"state": "running", "error": "", "warning": "", "device": "Clarett 8Pre", "sampleRate": 44100.0,
               "bufferFrames": 512, "generation": 3, "cycles": 1000, "renderOrder": "after-host", "late": 0,
               "lateAnchors": 0, "dropped": 0, "fenced": 0, "refused": 0, "rejected": 0, "pushFailures": 0,
               "overloads": 0, "rewinds": 0},
    "producer": {"activeVoices": 0, "overflow": 0, "settingsPushFailures": 0},
    "ports": [
      {"id": "es8.out1", "owner": {"instanceId": 7, "label": "hil-42", "role": "voice", "signal": "pitch1"}, "reserved": null},
      {"id": "es8.out2", "owner": null, "reserved": null},
      {"id": "es8.out7", "owner": null, "reserved": "ES-5 data"},
      {"id": "es5.gate1", "owner": {"instanceId": 7, "label": "hil-42", "role": "voice", "signal": "gate1"}, "reserved": null}
    ],
    "portErrors": {}, "hostBlockSize": 512, "hostSampleRate": 44100.0
  })");
}
const std::vector<Claim> kVoiceClaims = {{"pitch1", "es8.out1"}, {"gate1", "es5.gate1"}};
}  // namespace

TEST_CASE("expectedClaims: the role's signals in order, refusals apart") {
  std::vector<Claim> refused;
  std::string err;
  auto c = expectedClaims(R"({"version":2,"role":"voice","voice":{"voices":2,"mode":"poly","slots":[
      {"pitchPort":"es8.out1","gatePort":"es5.gate1","table":""},{"pitchPort":"es5.gate2","gatePort":"es5.gate1","table":""}],
      "velocityPort":"es8.out3","modPort":"es8.out4"}})", refused, err);
  REQUIRE(err.empty());
  REQUIRE(c.size() == 4);
  CHECK(c[0].signal == "pitch1");
  CHECK(c[0].port == "es8.out1");
  CHECK(c[1].signal == "gate1");
  CHECK(c[1].port == "es5.gate1");
  CHECK(c[2].signal == "velocity");
  CHECK(c[3].signal == "mod");
  REQUIRE(refused.size() == 2);   // pitch2 on an ES-5 gate, gate2 on gate1's port
  CHECK(refused[0].signal == "pitch2");
  CHECK(refused[0].port == "needs an ES-8 output");
  CHECK(refused[1].signal == "gate2");
  c = expectedClaims(R"({"role":"cv","cv":{"slots":[{"port":"es8.out1","range":"pm5","slewMs":0}]}})", refused, err);
  REQUIRE(c.size() == 1);
  CHECK(c[0].signal == "cv1");
  CHECK(refused.empty());
  c = expectedClaims(R"({"role":"clock","clock":{"clockPort":"es5.gate1","runPort":null,"resetPort":"es5.gate3"}})", refused, err);
  REQUIRE(c.size() == 2);
  CHECK(c[1].signal == "reset");
  CHECK(expectedClaims("not json", refused, err).empty());
  CHECK_FALSE(err.empty());
}

TEST_CASE("expectedClaims (M4): a Mixer's outputs, routes riding in the payload") {
  std::vector<Claim> refused;
  std::string err;
  const auto c = expectedClaims(R"({"version":2,"role":"mixer","mixer":{"outputs":[1,2],"routes":[
      {"id":1,"source":"es8.in1","dest":"mixer","index":1,"amount":1.0},
      {"id":2,"source":"es8.in1","dest":"mixer","index":2,"amount":0.0,"offset":3.0}]}})", refused, err);
  REQUIRE(err.empty());
  REQUIRE(c.size() == 2);
  CHECK(c[0].signal == "mix1");
  CHECK(c[0].port == "es8.out1");
  CHECK(c[1].signal == "mix2");
  CHECK(c[1].port == "es8.out2");
  CHECK(refused.empty());
}

TEST_CASE("snapshotLine: this label's JSON only") {
  const std::string snap = runningSnapshot().dump();
  auto j = snapshotLine("2026-10-28T20:23:16.065-0700 " + snap, "hil-42");
  REQUIRE(j.has_value());
  CHECK((*j)["instanceId"] == 7);
  CHECK_FALSE(snapshotLine("2026-10-28T20:23:16.065-0700 " + snap, "hil-43").has_value());
  CHECK_FALSE(snapshotLine("2026-10-28T20:23:16.065-0700 dispose main=1 editorOpen=0", "hil-42").has_value());
  CHECK_FALSE(snapshotLine("2026-10-28T20:23:16.065-0700 editor {\"instance\":{\"label\":\"hil-42\"}}", "hil-42").has_value());
  CHECK_FALSE(snapshotLine("", "hil-42").has_value());
  CHECK_FALSE(snapshotLine("2026-10-28T20:23:16.065-0700 {\"instance\":{\"label\":\"hil-42\"", "hil-42").has_value());   // cut short
}

TEST_CASE("readiness: hardware") {
  json s = runningSnapshot();
  CHECK(readiness(s, kVoiceClaims, true).ready);
  CHECK_FALSE(readiness(s, kVoiceClaims, false).ready);   // a self-test snapshot carries the RACKBRIDGE_NO_DEVICE error
  {
    json t = s;
    t["ports"][3]["owner"] = nullptr;   // gate1 missing
    const Readiness r = readiness(t, kVoiceClaims, true);
    CHECK_FALSE(r.ready);
    CHECK(r.why.find("gate1") != std::string::npos);
  }
  {
    json t = s;
    t["ports"][0]["owner"]["instanceId"] = 2;   // a foreign owner
    const Readiness r = readiness(t, kVoiceClaims, true);
    CHECK_FALSE(r.ready);
    CHECK(r.why.find("pitch1") != std::string::npos);
  }
  {
    json t = s;
    t["ports"][0]["owner"]["signal"] = "pitch2";
    CHECK_FALSE(readiness(t, kVoiceClaims, true).ready);
  }
  {
    json t = s;
    t["portErrors"] = json{{"table1", "no such table"}};
    const Readiness r = readiness(t, kVoiceClaims, true);
    CHECK_FALSE(r.ready);
    CHECK(r.why.find("table1") != std::string::npos);
  }
  {
    json t = s;
    t["bridge"]["state"] = "stopped";
    const Readiness r = readiness(t, kVoiceClaims, true);
    CHECK_FALSE(r.ready);
    CHECK(r.why.find("stopped") != std::string::npos);
  }
  {
    json t = s;
    t["bridge"]["error"] = "device lost";
    CHECK_FALSE(readiness(t, kVoiceClaims, true).ready);
  }
  {
    json t = s;
    t["bridge"]["generation"] = 0;
    CHECK_FALSE(readiness(t, kVoiceClaims, true).ready);
  }
  {
    json t = s;
    t["bridge"]["renderOrder"] = "unknown";
    CHECK_FALSE(readiness(t, kVoiceClaims, true).ready);
    t["bridge"]["renderOrder"] = "before-host";
    CHECK(readiness(t, kVoiceClaims, true).ready);
  }
  CHECK_FALSE(readiness(json::object(), kVoiceClaims, true).ready);
  CHECK(readiness(s, {}, true).ready);
}

TEST_CASE("readiness: self-test") {
  json s = runningSnapshot();
  s["bridge"]["state"] = "error";
  s["bridge"]["error"] = "device disabled by RACKBRIDGE_NO_DEVICE";
  s["bridge"]["generation"] = 0;
  s["bridge"]["renderOrder"] = "unknown";
  CHECK(readiness(s, kVoiceClaims, false).ready);
  CHECK_FALSE(readiness(s, kVoiceClaims, true).ready);
  json t = s;
  t["bridge"]["generation"] = 1;
  CHECK_FALSE(readiness(t, kVoiceClaims, false).ready);
  t = s;
  t["bridge"]["error"] = "";
  CHECK_FALSE(readiness(t, kVoiceClaims, false).ready);
  t = s;
  t["ports"][0]["owner"] = nullptr;
  CHECK_FALSE(readiness(t, kVoiceClaims, false).ready);
}

TEST_CASE("readsInputs and readiness (M4): an input case waits for the microphone and inputs.on") {
  const std::string mixer = R"({"version":2,"role":"mixer","mixer":{"outputs":[1,2],"routes":[
      {"id":1,"source":"es8.in1","dest":"mixer","index":1,"mode":"calibrated","quantize":false,"on":true,
       "amount":1.0,"offset":0.0,"slewMs":0.0}]}})";
  CHECK(readsInputs(mixer));
  std::string off = mixer;
  off.replace(off.find("\"on\":true"), 9, "\"on\":false");
  CHECK_FALSE(readsInputs(off));   // a route that is off reads nothing
  CHECK_FALSE(readsInputs(R"({"role":"cv","cv":{"slots":[{"port":"es8.out1","range":"pm5","slewMs":0}]}})"));
  CHECK_FALSE(readsInputs("not json"));
  std::string far = mixer;   // review fix: an input the migrated studio does not have reads nothing
  far.replace(far.find("\"source\":\"es8.in1\""), 19, "\"source\":\"es9.in3\"");
  CHECK_FALSE(readsInputs(far));
  const std::string env = R"({"version":3,"role":"cv","cv":{"slots":[{"port":"es8.out1","range":"pm5","slewMs":0}],
      "routes":[{"id":1,"source":"env1","dest":"cvLevel","index":1,"mode":"calibrated","quantize":false,"on":true,
                 "amount":1.0,"offset":0.0,"slewMs":0.0}],
      "mod":{"env":[{"trigger":"input","inputPort":"es8.in2"}]}}})";
  CHECK(readsInputs(env));   // an Input envelope a route reads turns the inputs on, as in the plug-in

  json s = runningSnapshot();
  CHECK(readiness(s, kVoiceClaims, true).ready);
  CHECK_FALSE(readiness(s, kVoiceClaims, true, true).ready);   // no inputs object: not on
  s["inputs"] = json{{"allowed", true}, {"enabled", true}, {"on", false}, {"error", nullptr}, {"notice", nullptr},
                     {"asking", true}};
  CHECK(micAsking(s));
  Readiness r = readiness(s, kVoiceClaims, true, true);
  CHECK_FALSE(r.ready);
  CHECK(r.why.find("microphone") != std::string::npos);
  s["inputs"]["asking"] = false;
  r = readiness(s, kVoiceClaims, true, true);
  CHECK_FALSE(r.ready);
  CHECK(r.why.find("inputs.on") != std::string::npos);
  s["inputs"]["on"] = true;
  CHECK(readiness(s, kVoiceClaims, true, true).ready);
  s["inputs"]["notice"] = "Microphone access is off for this host";
  CHECK(micRefused(s) == "Microphone access is off for this host");
  CHECK_FALSE(readiness(s, kVoiceClaims, true, true).ready);
  // The self-test has no device and no inputs: `inputs` is ignored there.
  json t = runningSnapshot();
  t["bridge"]["state"] = "error";
  t["bridge"]["error"] = "device disabled by RACKBRIDGE_NO_DEVICE";
  t["bridge"]["generation"] = 0;
  CHECK(readiness(t, kVoiceClaims, false, true).ready);
}
