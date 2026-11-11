#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "doctest/doctest.h"
#include "lease_book.h"
#include "wants.h"

using rackbridge::InstanceState;
using rackbridge::PortId;
using rackbridge::V01Port;
using rackbridge::Role;
using rackbridge::plugin::LeaseBook;
using rackbridge::plugin::Wants;
using rackbridge::plugin::wantedPorts;
using Held = LeaseBook::Held;
using Errors = std::vector<std::pair<std::string, std::string>>;

namespace {
PortId out(int i) { return {V01Port::Es8Out, uint8_t(i)}; }
PortId gate(int i) { return {V01Port::Es5Gate, uint8_t(i)}; }
constexpr uint32_t kGen = 3;

// M7: the state names its ports; the wants resolve them. v0.1's sixteen ports, by name, header-only for this test (the
// plug-in's resolver is the bridge's studio table).
struct TestPorts final : rackbridge::PortResolver {
  std::optional<PortId> output(const std::string& name, std::string* why) const override {
    for (int i = 1; i <= 8; ++i) {
      if (name == "es8.out" + std::to_string(i)) return out(i);
      if (name == "es5.gate" + std::to_string(i)) return gate(i);
    }
    if (why) *why = "not in this studio";
    return std::nullopt;
  }
  int input(const std::string&) const override { return -1; }
  bool carriesLevels(PortId p) const override { return p.ordinal < 8; }   // v0.1's ES-8 outputs (ordinals 0..7)
};
const TestPorts kPorts;
std::string outName(int i) { return "es8.out" + std::to_string(i); }
std::string gateName(int i) { return "es5.gate" + std::to_string(i); }

// One ApplyPorts pass whose pushes all succeed, as the plug-in drives the book: shrink, registry, grant. Returns the revision.
uint32_t pass(LeaseBook& b, const std::vector<Held>& wanted, const std::vector<Held>& claimed, uint32_t gen, uint32_t revision) {
  if (const auto keep = b.shrinkFor(wanted, gen)) b.granted(*keep, gen, ++revision);
  b.applied(wanted, claimed);
  if (b.grantDue(gen)) b.granted(claimed, gen, ++revision);
  return revision;
}
}  // namespace

TEST_CASE("lease book: a complete pass is current once the renderer reports its grant") {
  LeaseBook b;
  const std::vector<Held> w = {{"pitch1", out(1)}, {"gate1", gate(1)}};
  CHECK_FALSE(b.current(w, kGen, 0));
  CHECK_FALSE(b.shrinkFor(w, kGen).has_value());        // no lease yet: nothing to shrink
  b.applied(w, w);
  CHECK(b.grantDue(kGen));
  b.granted(w, kGen, 2);                                 // mClaimRevision starts at 1 (Task 13): the first grant is 2
  CHECK_FALSE(b.current(w, kGen, 1));                    // the renderer still reports the previous revision
  CHECK(b.current(w, kGen, 2));
  CHECK(LeaseBook::maskOf(w) == (rackbridge::PortSet::of(0) | rackbridge::PortSet::of(8)));   // M7: a PortSet
  CHECK_FALSE(b.shrinkFor(w, kGen).has_value());        // the same wants again: nothing leaves ...
  CHECK_FALSE(b.grantDue(kGen));                         // ... and no grant is due
}

TEST_CASE("lease book: a shrink the ring refused leaves the book as it was: the new wants are not current") {
  LeaseBook b;
  const std::vector<Held> a = {{"test", out(1)}};
  const uint32_t rev = pass(b, a, a, kGen, 1);
  REQUIRE(b.current(a, kGen, rev));
  const std::vector<Held> t2 = {{"test", out(2)}};       // the user re-arms the test level on out 2
  const auto keep = b.shrinkFor(t2, kGen);
  REQUIRE(keep.has_value());
  CHECK(keep->empty());                                  // out 1 leaves
  // The SetLease push failed: ApplyPorts returns before applied(); the book records nothing ...
  CHECK(b.claimed() == a);
  CHECK_FALSE(b.current(t2, kGen, rev));                 // ... so a level meant for out 2 cannot be sent to out 1, the port still claimed
  CHECK(b.current(a, kGen, rev));                        // (the plug-in asks with the wants it has now, never the old ones)
}

TEST_CASE("lease book: the final grant refused leaves claimed and leased apart until the retry lands") {
  LeaseBook b;
  const std::vector<Held> a = {{"pitch1", out(1)}, {"gate1", gate(1)}};
  uint32_t rev = pass(b, a, a, kGen, 1);
  const std::vector<Held> w = {{"pitch1", out(3)}, {"gate1", gate(1)}};   // pitch 1 moves to out 3
  const auto keep = b.shrinkFor(w, kGen);
  REQUIRE(keep.has_value());
  CHECK(*keep == std::vector<Held>{{"gate1", gate(1)}});
  b.granted(*keep, kGen, ++rev);                         // the shrink went through and the renderer reports it ...
  b.applied(w, w);                                       // ... the registry gave us out 3 ...
  CHECK(b.grantDue(kGen));                               // ... and the final grant's push failed: nothing recorded
  CHECK_FALSE(b.current(w, kGen, rev));                  // claimed != leased: no settings against the shrunk grant
  b.granted(w, kGen, ++rev);                             // the retry
  CHECK_FALSE(b.current(w, kGen, rev - 1));
  CHECK(b.current(w, kGen, rev));
}

TEST_CASE("lease book: a refused claim does not block publication; a generation change needs a new grant") {
  LeaseBook b;
  const std::vector<Held> w = {{"pitch1", out(1)}, {"gate1", gate(1)}};
  const std::vector<Held> got = {{"gate1", gate(1)}};    // out 1 was taken: the error shows on the page, the gate plays
  const uint32_t rev = pass(b, w, got, kGen, 1);
  CHECK(b.current(w, kGen, rev));                        // the lease covers what we hold
  CHECK_FALSE(b.current(w, kGen + 1, rev));              // a restart: the renderer forgot the grant
  CHECK_FALSE(b.shrinkFor(w, kGen + 1).has_value());    // no lease under the new generation: nothing to shrink
  b.applied(w, w);
  CHECK(b.grantDue(kGen + 1));
}

TEST_CASE("lease book: the wants validated are the ones captured with the settings, not the state's wants now") {
  // PushRoleSettings builds its settings and captures WantedPorts().ports in one mStateMutex scope and hands those
  // wants to LeaseCurrent(): the AU's state thread may replace mState between two scopes (and restore it), so a
  // re-read would validate state B's wants for settings built from state A.
  LeaseBook b;
  const std::vector<Held> stateB = {{"cv1", out(2)}};   // the pass that completed: CV 1 on out 2
  const uint32_t rev = pass(b, stateB, stateB, kGen, 1);
  const std::vector<Held> stateA = {{"cv1", out(1)}};   // a state loaded meanwhile: CV 1 on out 1 with another range
  CHECK_FALSE(b.current(stateA, kGen, rev));            // settings built from A are not published against B's grant ...
  CHECK(b.current(stateB, kGen, rev));                  // ... settings built from B are, even if A was loaded after the capture
}

TEST_CASE("lease book: a shrink compares (signal, port) pairs, not ports: two signals swapping ports both leave") {
  // The same two ports stay wanted, but each by the other signal: the renderer must stop driving pitch 1 on out 1
  // and velocity on out 2 before the registry re-labels the claims, so the lease shrinks to nothing first.
  LeaseBook b;
  const std::vector<Held> a = {{"pitch1", out(1)}, {"velocity", out(2)}};
  const uint32_t rev = pass(b, a, a, kGen, 1);
  REQUIRE(b.current(a, kGen, rev));
  const std::vector<Held> w = {{"pitch1", out(2)}, {"velocity", out(1)}};
  const auto keep = b.shrinkFor(w, kGen);
  REQUIRE(keep.has_value());
  CHECK(keep->empty());
  CHECK(LeaseBook::maskOf(w) == LeaseBook::maskOf(a));   // the port masks alone cannot tell the two apart
}

TEST_CASE("lease book: muting a voice for calibration (the fence) is a grant of its own, current only once reported") {
  // M3: the calibrating voice is part of the grant (RackBridge::CalibrationFence). The same ports with another fence
  // is a new revision, so the renderer fences every command built before the mute (or before its end).
  LeaseBook b;
  const std::vector<Held> w = {{"pitch1", out(1)}, {"gate1", gate(1)}};
  uint32_t rev = pass(b, w, w, kGen, 1);            // the M2 grant: revision 2, no fence
  CHECK(b.current(w, kGen, rev));
  CHECK_FALSE(b.current(w, kGen, rev, 1));          // a publication under the mute waits for its own grant
  CHECK_FALSE(b.shrinkFor(w, kGen).has_value());    // the same ports: nothing to shrink ...
  b.applied(w, w);
  CHECK(b.grantDue(kGen, 1));                       // ... but the mute is a new grant
  b.granted(w, kGen, ++rev, 1);
  CHECK(b.fence() == 1);
  CHECK_FALSE(b.current(w, kGen, rev - 1, 1));      // the renderer still reports the grant without the mute
  CHECK(b.current(w, kGen, rev, 1));
  CHECK_FALSE(b.current(w, kGen, rev));             // nothing built without the mute is current under it
  CHECK_FALSE(b.grantDue(kGen, 1));
  CHECK(b.grantDue(kGen, 0));                       // the mute's end is a grant again
  CHECK(LeaseBook::maskOf(b.leased()) == LeaseBook::maskOf(w));   // the ports never changed
  // The epoch's rule in ApplyPorts: a Test claim during a run leaves the epoch unchanged; a voice port does not.
  std::vector<Held> withTest = w;
  withTest.push_back({"test", out(2)});
  CHECK_FALSE(LeaseBook::voicePortsDiffer(withTest, w));   // arming (or releasing) Output-trim Test
  CHECK_FALSE(LeaseBook::voicePortsDiffer(w, withTest));
  CHECK(LeaseBook::voicePortsDiffer(w, {{"pitch1", out(3)}, {"gate1", gate(1)}}));   // the pitch port moved
  CHECK(LeaseBook::voicePortsDiffer(w, {{"gate1", gate(1)}}));                       // the claim was lost
  CHECK(LeaseBook::claimOf(w, "pitch1") == out(1));                                   // ApplyPorts' cause: portLost only when the pitch claim moved
  CHECK_FALSE(LeaseBook::claimOf(w, "pitch2").has_value());
}

TEST_CASE("wants: the Voice role's signals in order; a continuous signal on an ES-5 gate is refused, not wanted") {
  InstanceState s;
  s.role = Role::Voice;
  s.voice.voices = 2;
  s.voice.slots[0].pitchPort = outName(1); s.voice.slots[0].gatePort = gateName(1);
  s.voice.slots[1].pitchPort = gateName(2);                    // a loaded state may carry this; setPort refuses it at the source
  s.voice.slots[1].gatePort = outName(4);                      // a gate on an ES-8 output is fine
  s.voice.slots[2].pitchPort = outName(5);                     // voice 3: not active with voices == 2
  s.voice.velocityPort = outName(2);
  s.voice.modPort = gateName(3);
  const Wants w = wantedPorts(s, kPorts, 0);
  CHECK(w.ports == std::vector<Held>{{"pitch1", out(1)}, {"gate1", gate(1)}, {"gate2", out(4)}, {"velocity", out(2)}});
  CHECK(w.errors == Errors{{"pitch2", "needs an ES-8 output"}, {"mod", "needs an ES-8 output"}});
}

TEST_CASE("wants: a port wanted twice fails the later signal; the test level is appended; Clock and CV roles; pure") {
  InstanceState s;
  s.role = Role::Clock;
  s.clock.clockPort = gateName(1); s.clock.runPort = gateName(1); s.clock.resetPort = outName(7);
  Wants w = wantedPorts(s, kPorts, 6);
  CHECK(w.ports == std::vector<Held>{{"clock", gate(1)}, {"reset", out(7)}, {"test", out(6)}});
  CHECK(w.errors == Errors{{"run", "same port as clock"}});
  s.role = Role::Cv;
  s.cv.slots[0].port = outName(8); s.cv.slots[7].port = outName(3);
  w = wantedPorts(s, kPorts, 3);                                   // the test level on a port the role uses: the test fails, the role keeps it
  CHECK(w.ports == std::vector<Held>{{"cv1", out(8)}, {"cv8", out(3)}});
  CHECK(w.errors == Errors{{"test", "same port as cv8"}});
  CHECK(wantedPorts(s, kPorts, 0).ports == std::vector<Held>{{"cv1", out(8)}, {"cv8", out(3)}});
  CHECK(wantedPorts(s, kPorts, 0).errors.empty());
  CHECK(wantedPorts(s, kPorts, 3).ports == w.ports);              // pure: the same answer every time, nothing accumulates
  CHECK(wantedPorts(s, kPorts, 3).errors == w.errors);
}

TEST_CASE("wants (M4): the Mixer role claims its outputs as mix<n>; the trim run's reference comes last") {
  InstanceState s;
  s.role = Role::Mixer;
  s.mixer.outputPorts[0] = "es8.out1";
  s.mixer.outputPorts[6] = "es8.out7";
  s.cv.slots[0].port = outName(2);                             // another role's port: not wanted while the role is Mixer
  Wants w = wantedPorts(s, kPorts, 0, 4);
  CHECK(w.ports == std::vector<Held>{{"mix1", out(1)}, {"mix7", out(7)}, {"reference", out(4)}});
  CHECK(w.errors.empty());
  w = wantedPorts(s, kPorts, 4, 7);                                // the test level and the reference on taken ports fail
  CHECK(w.ports == std::vector<Held>{{"mix1", out(1)}, {"mix7", out(7)}, {"test", out(4)}});
  CHECK(w.errors == Errors{{"reference", "same port as mix7"}});
  CHECK(wantedPorts(s, kPorts, 0, 9).ports == std::vector<Held>{{"mix1", out(1)}, {"mix7", out(7)}});   // out of range: none
}

TEST_CASE("wants (M5): each active voice's Aux port after its gate; an ES-5 gate is refused") {
  InstanceState s;
  s.role = Role::Voice;
  s.voice.voices = 3;
  s.voice.slots[0].pitchPort = outName(1); s.voice.slots[0].gatePort = gateName(1); s.voice.slots[0].auxPort = outName(5);
  s.voice.slots[1].auxPort = gateName(2);                      // a continuous signal: needs an ES-8 output
  s.voice.slots[2].auxPort = outName(1);                       // voice 1's pitch port
  s.voice.slots[3].auxPort = outName(8);                       // voice 4: not active with voices == 3
  s.voice.velocityPort = outName(5);                           // the Aux port of voice 1 holds it
  const Wants w = wantedPorts(s, kPorts, 0);
  CHECK(w.ports == std::vector<Held>{{"pitch1", out(1)}, {"gate1", gate(1)}, {"aux1", out(5)}});
  CHECK(w.errors == Errors{{"aux2", "needs an ES-8 output"}, {"aux3", "same port as pitch1"}, {"velocity", "same port as aux1"}});
  CHECK(rackbridge::plugin::continuousSignal("aux1"));
  s.role = Role::Cv;                                       // another role: the voices' ports are not wanted
  CHECK(wantedPorts(s, kPorts, 0).ports.empty());
}

TEST_CASE("voicePortsDiffer (M4): the trim run's reference claim is not a voice port") {
  const std::vector<Held> voice = {{"pitch1", out(1)}, {"gate1", gate(1)}};
  std::vector<Held> withReference = voice;
  withReference.push_back({"reference", out(2)});
  CHECK_FALSE(LeaseBook::voicePortsDiffer(voice, withReference));
  CHECK(LeaseBook::voicePortsDiffer(voice, {{"pitch1", out(1)}, {"mix2", out(2)}}));
}

TEST_CASE("wants (M7): a name the studio cannot resolve is an error, not a claim, and the state keeps it") {
  InstanceState s;
  s.role = Role::Voice;
  s.voice.slots[0].pitchPort = "es3.out2";               // a module this studio does not have (design §6.3)
  s.voice.slots[0].gatePort = gateName(1);
  const Wants w = wantedPorts(s, kPorts, 0);
  CHECK(w.ports == std::vector<Held>{{"gate1", gate(1)}});
  CHECK(w.errors == Errors{{"pitch1", "es3.out2 — not in this studio"}});
  CHECK(s.voice.slots[0].pitchPort == "es3.out2");
  s.role = Role::Mixer;
  s.mixer.outputPorts[2] = "es3-2.out4";
  s.mixer.outputPorts[3] = gateName(2);                   // a Mixer output carries a level (M7: "mix" is continuous)
  const Wants m = wantedPorts(s, kPorts, 0);
  CHECK(m.ports.empty());
  CHECK(m.errors == Errors{{"mix3", "es3-2.out4 — not in this studio"}, {"mix4", "needs an ES-8 output"}});
}

TEST_CASE("phase D fixes E: the gate identity a grant publishes: the ports its current role uses as gates") {
  // SetGatePorts (command.h) carries, with the grant's revision, the ports whose signal is a voice gate: every discard
  // cleanup lowers them (Renderer::silenceInstance), whatever they held before (a CV level the new role made a gate).
  const std::vector<Held> held{{"pitch1", rackbridge::PortId(0)}, {"gate1", rackbridge::PortId(1)}, {"velocity", rackbridge::PortId(2)},
                               {"gate2", rackbridge::PortId(9)}, {"clock", rackbridge::PortId(4)}, {"cv1", rackbridge::PortId(5)}};
  CHECK(LeaseBook::gateMaskOf(held) == (rackbridge::PortSet::of(1) | rackbridge::PortSet::of(9)));
  CHECK(LeaseBook::gateMaskOf({}) == rackbridge::PortSet{});
}
