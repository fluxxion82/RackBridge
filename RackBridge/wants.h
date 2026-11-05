#pragma once
// The (signal, port) pairs an instance wants in the registry, from its state: the active role's signals in a fixed
// order, plus the Calibrate page's test level and (M4) the input trim run's reference output. M5: each active voice's
// Aux output ("aux<n>", after its gate; a continuous signal, so an ES-8 output only). Pure (main thread, under
// mStateMutex; tests/lease_book_test.cpp covers it), so PushRoleSettings and PushTestLevel may call it every OnIdle. Two things are refused here rather than claimed: a
// continuous signal (pitch, velocity, mod, cv) on an ES-5 gate, which carries 0 or 5 V only (a loaded state may
// carry one; setPort refuses it at the source), and a port wanted twice within the instance (the later signal
// fails, the test level included). The errors go to mPortErrors, which ApplyPorts publishes under mStateMutex.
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
  return id.rfind("pitch", 0) == 0 || id == "velocity" || id == "mod" || id.rfind("cv", 0) == 0 || id.rfind("aux", 0) == 0;
}

// testOut: the Calibrate page's armed output (1..8), 0 when off. referenceOut (M4): the input trim run's reference
// output (1..8, signal "reference", role "calibrate"), 0 when no run holds one.
inline Wants wantedPorts(const InstanceState& s, int testOut, int referenceOut = 0) {
  Wants w;
  const auto add = [&w](const std::string& signal, const std::optional<PortId>& p) {
    if (!p) return;
    if (continuousSignal(signal) && p->kind == PortKind::Es5Gate) { w.errors.emplace_back(signal, "needs an ES-8 output"); return; }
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
      // M4: each claimed output is its own signal, "mix<n>" on ES-8 out n (an ES-8 output by construction).
      for (int i = 0; i < MixerSettings::kOutputs; ++i)
        if (s.mixer.outputs[size_t(i)]) add("mix" + std::to_string(i + 1), PortId{PortKind::Es8Out, uint8_t(i + 1)});
      break;
  }
  if (testOut >= 1 && testOut <= kEs8Outs) add("test", PortId{PortKind::Es8Out, uint8_t(testOut)});
  if (referenceOut >= 1 && referenceOut <= kEs8Outs) add("reference", PortId{PortKind::Es8Out, uint8_t(referenceOut)});
  return w;
}

}  // namespace rackbridge::plugin
