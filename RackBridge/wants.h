#pragma once
// The (signal, port) pairs an instance wants in the registry, from its state: the active role's signals in a fixed
// order, plus the Calibrate page's test level and (M4) the input trim run's reference output. M5: each active voice's
// Aux output ("aux<n>", after its gate; a continuous signal, so an ES-8 output only). Pure (main thread, under
// mStateMutex; tests/lease_book_test.cpp covers it), so PushRoleSettings and PushTestLevel may call it every OnIdle. Two things are refused here rather than claimed: a
// continuous signal (pitch, velocity, mod, cv) on an ES-5 gate, which carries 0 or 5 V only (a loaded state may
// carry one; setPort refuses it at the source), and a port wanted twice within the instance (the later signal
// fails, the test level included). The errors go to mPortErrors, which ApplyPorts publishes under mStateMutex.
// M7 (design §6.3): the state names its ports; `ports` resolves each name on the current studio, and a name it cannot
// resolve is an error ("es3.out2 — not in this studio"), not a claim: the name stays in the state.
#include "rackbridge/config.h"
#include "rackbridge/ports.h"

#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace rackbridge::plugin {

struct Wants {
  std::vector<std::pair<std::string, PortId>> ports;         // (signal id, port), in signal order
  std::vector<std::pair<std::string, std::string>> errors;   // (signal id, reason)
};

inline bool continuousSignal(const std::string& id) {
  return id.rfind("pitch", 0) == 0 || id == "velocity" || id == "mod" || id.rfind("cv", 0) == 0 || id.rfind("aux", 0) == 0 ||
         id.rfind("mix", 0) == 0 ||   // M7: a Mixer output may be any port now, and it carries a level
         id == "test" || id == "reference";   // T17a-1: a test level and the trim's reference are levels too
}

// M7: the Mixer's claim signal for slot k (1..8): "mix<k>" (M4's "mix<n>" on ES-8 out n: a v0.1 state's slot n holds
// es8.out<n>, so its signals and the editor's portErrors keys stay).
inline std::string mixerSignal(int slot) { return "mix" + std::to_string(slot); }

// testPort: the Calibrate page's armed output, "" when off. referencePort (M4): the input trim run's reference output
// (signal "reference", role "calibrate"), "" when no run holds one. M7 Task 17a: both by name; `ports` resolves every name.
inline Wants wantedPorts(const InstanceState& s, const PortResolver& ports, const std::string& testPort,
                         const std::string& referencePort) {
  Wants w;
  const auto add = [&w, &ports](const std::string& signal, const PortRef& name) {
    if (name.empty()) return;
    std::string why;
    const std::optional<PortId> p = ports.output(name, &why);
    if (!p) { w.errors.emplace_back(signal, name + " — " + why); return; }
    if (continuousSignal(signal) && !ports.carriesLevels(*p)) { w.errors.emplace_back(signal, "needs an ES-8 output"); return; }
    for (const auto& [other, q] : w.ports)
      if (q == *p) { w.errors.emplace_back(signal, "same port as " + other); return; }
    w.ports.emplace_back(signal, *p);
  };
  switch (s.role) {
    case Role::Clock:
      add("clock", s.clock.clockPort);
      add("run", s.clock.runPort);
      add("reset", s.clock.resetPort);
      break;
    case Role::Voice:
      for (int v = 0; v < s.voice.voices && v < VoiceSettings::kMaxVoices; ++v) {
        add("pitch" + std::to_string(v + 1), s.voice.slots[size_t(v)].pitchPort);
        add("gate" + std::to_string(v + 1), s.voice.slots[size_t(v)].gatePort);
        add("aux" + std::to_string(v + 1), s.voice.slots[size_t(v)].auxPort);   // M5: the voice's Aux output, in volts
      }
      add("velocity", s.voice.velocityPort);
      add("mod", s.voice.modPort);
      break;
    case Role::Cv:
      for (int i = 0; i < CvSettings::kSlots; ++i) add("cv" + std::to_string(i + 1), s.cv.slots[size_t(i)].port);
      break;
    case Role::Mixer:
      // M4: each claimed output is its own signal; M7: "mix<k>" for slot k, on the port the slot names.
      for (int i = 0; i < MixerSettings::kOutputs; ++i) add(mixerSignal(i + 1), s.mixer.outputPorts[size_t(i)]);
      break;
  }
  add("test", testPort);
  add("reference", referencePort);
  return w;
}

// v0.1's numbers (the tests): testOut and referenceOut 1..8 are es8.out<n>, anything else none.
inline Wants wantedPorts(const InstanceState& s, const PortResolver& ports, int testOut, int referenceOut = 0) {
  const auto name = [](int n) { return n >= 1 && n <= kEs8Outs ? "es8.out" + std::to_string(n) : std::string(); };
  return wantedPorts(s, ports, name(testOut), name(referenceOut));
}

}  // namespace rackbridge::plugin
