#pragma once
// M5 modulators (design §3-§6): two LFOs and two envelopes per Voice, CV and Mixer instance, route sources next to
// ES-8 in 1-4. This header is the pure part: the generators' settings (saved with the instance, carried in its route
// bank) and their normalisation, the instance's transport as the generators see it per frame, and one frame of each
// generator. Generators produce volts (design §3): an LFO -5..+5 V (bipolar) or 0..+10 V (unipolar), an envelope
// 0..+10 V.
// Threads: normalise*() on main (no allocation, so tests may call them anywhere); every RB_NONBLOCKING function on the
// io thread (the Renderer).
#include <array>
#include <cstdint>
#include "rackbridge/clock_generator.h"
#include "rackbridge/nonblocking.h"

namespace rackbridge {

inline constexpr int kLfos = 2;
inline constexpr int kEnvelopes = 2;
inline constexpr double kLfoMinHz = 0.01, kLfoMaxHz = 100.0;     // free rate, log in the editor
inline constexpr double kLfoMinWidth = 5.0, kLfoMaxWidth = 95.0;  // square width, percent
inline constexpr double kEnvMinMs = 0.5, kEnvMaxMs = 30000.0;    // attack, decay, release
inline constexpr double kEnvMaxThresholdV = 10.0;                // input trigger threshold, +-
inline constexpr double kEnvHysteresisV = 0.2;                   // design §5: fixed
inline constexpr double kEnvCurveK = 5.0;                        // curve +1: (e^(5u) - 1) / (e^5 - 1)
inline constexpr double kModJumpBeats = 0.125;                   // a song position step larger than this is a locate (ClockGenerator's rule)

enum class LfoShape : uint8_t { Sine = 0, Triangle, SawUp, SawDown, Square, Random, SmoothRandom };
enum class LfoRateMode : uint8_t { Free = 0, Sync };
enum class LfoPolarity : uint8_t { Bipolar = 0, Unipolar };
enum class EnvTrigger : uint8_t { Loop = 0, Gate, Input, Grid };
// Note divisions (design §4): 8 bars to 1/32, straight, dotted or triplet. A bar is four quarter notes (Live's
// transport reaches the bridge as quarter notes, without the time signature).
enum class DivisionBase : uint8_t { Bars8 = 0, Bars4, Bars2, Bar1, Half, Quarter, Eighth, Sixteenth, ThirtySecond };
enum class DivisionKind : uint8_t { Straight = 0, Dotted, Triplet };
struct NoteDivision {
  DivisionBase base{DivisionBase::Quarter};
  DivisionKind kind{DivisionKind::Straight};
};
// In quarter notes: Bars8 32 ... ThirtySecond 0.125; dotted x 1.5, triplet x 2/3. An unknown byte reads as a quarter.
double divisionBeats(NoteDivision d) noexcept RB_NONBLOCKING;

// One LFO (design §4). Trivially copyable: it rides in a RouteBank.
struct LfoSettings {
  LfoShape shape{LfoShape::Sine};
  LfoRateMode rateMode{LfoRateMode::Free};
  float rateHz{1.f};                        // free: kLfoMinHz..kLfoMaxHz
  NoteDivision division{};                  // sync
  float phaseDeg{0.f};                      // 0..360: where a reset (free) or the song position's bar line (sync) starts the cycle
  LfoPolarity polarity{LfoPolarity::Bipolar};
  float widthPct{50.f};                     // square: the high part of the cycle, kLfoMinWidth..kLfoMaxWidth
  bool resetOnTransport{false};             // free: the phase restarts at the sample Live starts
  bool resetOnNote{false};                  // a voice's gate rising restarts the phase (no gates outside a Voice: no effect)
};

// One envelope (design §5). Trivially copyable.
struct EnvSettings {
  EnvTrigger trigger{EnvTrigger::Loop};
  float attackMs{10.f};                     // kEnvMinMs..kEnvMaxMs each
  float decayMs{300.f};
  float releaseMs{300.f};
  float sustainPct{70.f};                   // 0..100 % of 10 V; Gate and Input only
  float curve{0.f};                         // -1 log .. 0 linear .. +1 exp
  uint8_t input{1};                         // Input: ES-8 in 1..4
  float thresholdV{1.f};                    // Input: -kEnvMaxThresholdV..+kEnvMaxThresholdV, kEnvHysteresisV below to fall
  NoteDivision division{};                  // Grid
  bool resetOnTransport{false};             // Loop: the attack restarts (from the current level) at the sample Live starts
};

// An instance's generators (design §7: VoiceSettings, CvSettings and MixerSettings gain `mod`). Trivially copyable.
struct ModSettings {
  std::array<LfoSettings, kLfos> lfo{};
  std::array<EnvSettings, kEnvelopes> env{};
};

// Main. Each field clamped to its range; a non-finite number, or an enum byte outside its values, reads its default.
// phaseDeg is clamped to 0..360 (360 and 0 are the same phase), input to 1..4 (outside: 1).
void normaliseLfo(LfoSettings& l) noexcept RB_NONBLOCKING;
void normaliseEnv(EnvSettings& e) noexcept RB_NONBLOCKING;
void normaliseMod(ModSettings& m) noexcept RB_NONBLOCKING;

// The instance's transport as its generators see it (design §6): the anchor of its latest accepted Transport command
// (song position and tempo at a device sample, as the Clock role's ClockGenerator keeps it), and what the previous frame
// saw. The Renderer keeps one per route entry, applies every Transport of the instance to it at its due sample and
// stops it when the liveness window times out (no Transport for livenessFrames: treated as stopped).
struct ModTransport {
  TransportState t{};        // t.sampleRate is unused: modClockAt() takes the device rate
  bool have{false};          // a Transport was accepted
  bool live{false};          // the last accepted one was running and the liveness window has not timed out
  int64_t lastSample{0};     // its due sample
  bool wasRunning{false};    // the previous frame's view
  double lastBeat{0.0};
  bool haveLast{false};
};
// false, and nothing changes, for a running transport outside ClockGenerator's operating domain (tempo outside
// [kMinTempo, kMaxTempo], non-finite ppq or |ppq| > 1e12, |atSample| > kMaxSampleMagnitude); a stopped one is always
// accepted and keeps the previous numbers where its own are out of domain.
bool modTransportAccept(ModTransport& m, const TransportState& t) noexcept RB_NONBLOCKING;
void modTransportStop(ModTransport& m) noexcept RB_NONBLOCKING;   // the liveness timeout: stopped at the last numbers

// One frame of the transport, for every generator of the instance.
struct ModClock {
  double sampleRate{48000.0};
  bool running{false};       // Live plays at this frame
  bool started{false};       // ... and did not at the previous frame
  bool jumped{false};        // running at both frames and the song position is more than kModJumpBeats from the previous frame's plus one frame (a locate, a loop)
  double beat{0.0};          // song position in quarter notes: the anchor extrapolated while running, the anchor's while stopped
  double beatsPerFrame{120.0 / 60.0 / 48000.0};   // the last tempo, also while stopped
};
// The frame at device sample s (non-decreasing from call to call); updates m's previous-frame view.
ModClock modClockAt(ModTransport& m, int64_t s, double sampleRate) noexcept RB_NONBLOCKING;

// LFO state, one per instance and LFO (design §4: an instance LFO is shared by its voices).
struct LfoState {
  double p{0.0};             // phase in cycles, [0, 1), without the phase offset
  int64_t wraps{0};          // whole cycles: counted (free, and synced while stopped) or floor(beat / division) (synced while running)
  int64_t cycle{0};          // the cycle the random values belong to: wraps plus the phase offset's carry
  uint64_t rng{0};           // random and smooth random: splitmix64 state
  double from{0.0}, to{0.0}; // random: the cycle's value is `to`; smooth random goes from `from` to `to` over the cycle (-1..1)
  bool primed{false};        // the random values are drawn at the first frame
};
// The seed of an instance's LFO: fixed per instance id and LFO index, so a test repeats it (design §4).
uint64_t lfoSeed(uint32_t instanceId, int lfo) noexcept RB_NONBLOCKING;
void resetLfo(LfoState& s, uint64_t seed) noexcept RB_NONBLOCKING;   // phase 0, the seed, values drawn at the next frame
// The shape at output phase y (0..1, offset included) as -1..1; Random and SmoothRandom read the state's values.
double lfoWave(const LfoState& s, const LfoSettings& l, double y) noexcept RB_NONBLOCKING;
// One frame: the phase at this frame (a reset first: noteOn with resetOnNote, the transport's start with
// resetOnTransport, both to phase 0; synced while running: beat / division), the value in volts, then the phase moved on
// one frame (free: rateHz / rate; synced while stopped: the last tempo's beats / division). Settings may change
// between frames: the phase carries on (design §4: an edit never resets it).
double stepLfo(LfoState& s, const LfoSettings& l, const ModClock& c, bool noteOn) noexcept RB_NONBLOCKING;

}  // namespace rackbridge
