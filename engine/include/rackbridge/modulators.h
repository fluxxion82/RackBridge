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
#include "rackbridge/port_name.h"
#include "rackbridge/studio_limits.h"

namespace rackbridge {

inline constexpr int kLfos = 2;
inline constexpr int kEnvelopes = 2;
inline constexpr double kLfoMinHz = 0.01, kLfoMaxHz = 100.0;     // free rate, log in the editor
inline constexpr double kLfoMinWidth = 5.0, kLfoMaxWidth = 95.0;  // square width, percent
inline constexpr double kEnvMinMs = 0.5, kEnvMaxMs = 30000.0;    // attack, decay, release
inline constexpr double kEnvMaxThresholdV = 10.0;                // input trigger threshold, +-
inline constexpr double kEnvHysteresisV = 0.2;                   // design §5: fixed
inline constexpr double kEnvInputDebounceMs = 0.5;               // M6: an input level change counts after this long (converter ringing)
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
  uint8_t input{1};                         // Input: ES-8 in 1..4. M7: in a bank, the device-local input 1..24 main resolved
                                            // inputPort to (0: unresolved, reads low); in the state, es8.in<n>'s n, else 0
  PortName inputPort{};                     // M7: Input: the input port's name, the persisted identity (design §5.4)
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
// phaseDeg is clamped to 0..360 (360 and 0 are the same phase), input to 0..24 (outside: 1; M7: 0 = unresolved).
void normaliseLfo(LfoSettings& l) noexcept RB_NONBLOCKING;
void normaliseEnv(EnvSettings& e) noexcept RB_NONBLOCKING;
void normaliseMod(ModSettings& m) noexcept RB_NONBLOCKING;

// The instance's transport as its generators see it (design §6): the anchor of its latest accepted Transport command
// (song position and tempo at a device sample, as the Clock role's ClockGenerator keeps it), and what the previous frame
// saw. The Renderer keeps one per route entry, applies every Transport of the instance to it at its due sample and
// holds it when the liveness window times out (no Transport for livenessFrames: modTransportHold, stopped at the last
// numbers, but Live did not stop, so the next running Transport is not a start).
struct ModTransport {
  TransportState t{};        // t.sampleRate is unused: modClockAt() takes the device rate
  bool have{false};          // a Transport was accepted
  bool live{false};          // the last accepted one was running and the liveness window has not timed out (then held)
  int64_t lastSample{0};     // its due sample
  bool wasRunning{false};    // the previous frame's view
  double lastBeat{0.0};
  bool haveLast{false};
  bool held{false};          // stopped by modTransportHold while running: the next running Transport is not a start
};
// false, and nothing changes, for a running transport outside ClockGenerator's operating domain (tempo outside
// [kMinTempo, kMaxTempo], non-finite ppq or |ppq| > 1e12, |atSample| > kMaxSampleMagnitude); a stopped one is always
// accepted and keeps the previous numbers where its own are out of domain.
bool modTransportAccept(ModTransport& m, const TransportState& t) noexcept RB_NONBLOCKING;
void modTransportStop(ModTransport& m) noexcept RB_NONBLOCKING;   // stopped at the last numbers (modTransportHold's stop)
// The liveness timeout (design §13, Phase B), the io core's stop for a suspended slot, or a running Transport stopped
// while pending (kTransportHold): stopped at the last numbers as modTransportStop, but Live did not stop: if it was
// running, the first running Transport accepted after it is not a start (no resetOnTransport), and a host's stopped one
// after it ends the hold (a later start is one).
void modTransportHold(ModTransport& m) noexcept RB_NONBLOCKING;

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
  double start{0.0};         // smooth random: the output phase its glide began at (0, or where a reset fell in the cycle)
  bool primed{false};        // the random values are drawn at the first frame
  double y{0.0};             // M6: the output phase (offset included, 0..1) the last frame read: the editor's phase cursor
  double hz{0.0};            // M6: the rate the last frame moved on at, in cycles per second (free: rateHz; synced: the tempo's)
};
// The seed of an instance's LFO: fixed per instance id and LFO index, so a test repeats it (design §4).
uint64_t lfoSeed(uint32_t instanceId, int lfo) noexcept RB_NONBLOCKING;
void resetLfo(LfoState& s, uint64_t seed) noexcept RB_NONBLOCKING;   // phase 0, the seed, values drawn at the next frame
// The shape at output phase y (0..1, offset included) as -1..1; Random and SmoothRandom read the state's values.
double lfoWave(const LfoState& s, const LfoSettings& l, double y) noexcept RB_NONBLOCKING;
// One frame: the phase at this frame (a reset first: noteOn with resetOnNote, the transport's start with
// resetOnTransport, both to phase 0 and a new cycle, so random draws a new value and smooth random glides to one from
// the level it had, over what is left of the cycle after the offset; synced while running: beat / division, except that
// a step back across a cycle's start (the offset included) smaller than one frame's worth of beats, reporting jitter,
// holds the cycle at its start), the value in volts, then the phase moved
// on one frame (free: rateHz / rate; synced while stopped: the last tempo's beats / division). Settings may change
// between frames: the phase carries on (design §4: an edit never resets it).
double stepLfo(LfoState& s, const LfoSettings& l, const ModClock& c, bool noteOn) noexcept RB_NONBLOCKING;

// Envelope state (design §5), one per instance and envelope, or one per voice for a Gate envelope in a Voice instance.
// The stages run on a linear position u (0..1); the output is 10 V x envCurve(u, curve), so the curve shapes every stage
// the same way: with curve +1 a rise starts slowly and a fall starts fast (an analogue decay), with -1 the reverse.
enum class EnvStage : uint8_t { Idle = 0, Attack, Decay, Sustain, Release };
struct EnvState {
  double u{0.0};
  EnvStage stage{EnvStage::Idle};
  double releaseStep{0.0};   // per frame, fixed when the release began: a release takes releaseMs from any level
  double settleStep{0.0};    // Decay towards the sustain level from either side, per frame, fixed when it began (a high
                             // trigger's takeover, a sustain edit while sustaining or above a decaying level): decayMs
                             // from any level; 0: the decay's own rate, (1 - sustain position) / decay frames
  bool high{false};          // Gate, Input: the trigger's level at the previous frame (Input with its hysteresis)
  int32_t inputRun{0};       // Input (M6): consecutive frames the comparator has read the other level (the debounce)
  int64_t grid{0};           // Grid: the last grid point (floor(beat / division)) seen
  bool gridPrimed{false};
  double gridDiv{0.0};       // Grid: the division (beats) `grid` counts in
  double gridBeat{0.0};      // Grid: the song position at the previous frame
  EnvTrigger trigger{EnvTrigger::Loop};   // the trigger at the previous frame (a change takes over from there)
  bool stepped{false};       // a frame has run: the first frame is not a trigger change
  double end{0.0};           // the sustain position, envCurveInverse(sustainPct / 100, curve), cached for the two below
  float endSustainPct{0.f};
  float endCurve{0.f};
  bool haveEnd{false};
};
// What one frame of an envelope reads besides the transport.
struct EnvInputs {
  bool gate{false};          // Gate: the voice's gate (false for a shared copy: no gates outside a Voice's voice routes)
  bool inputValid{false};    // Input: the ES-8 input delivered, not held by a trim run (otherwise it reads low)
  double inputVolts{0.0};    // Input: its trimmed volts (a non-finite value reads low)
  bool manual{false};        // M6: the editor's Trigger button is held: a Gate or an Input envelope reads high
};
// M6: the frames an Input envelope's comparator must read the other level, consecutively, before it counts:
// kEnvInputDebounceMs at the rate, at least 1 (24 at 48 kHz, 22 at 44.1 kHz).
int32_t envInputDebounceFrames(double sampleRate) noexcept RB_NONBLOCKING;
// The output fraction at linear position u (0..1): (e^(k u) - 1) / (e^k - 1), k = kEnvCurveK x curve; u itself at curve 0.
double envCurve(double u, double curve) noexcept RB_NONBLOCKING;
double envCurveInverse(double v, double curve) noexcept RB_NONBLOCKING;   // the u whose envCurve is v (0..1)
// One frame. The trigger first: Loop starts when idle (at the first frame, and again when its decay ends) and, with
// resetOnTransport, at the transport's start; Gate and Input start when their level rises (Input: above thresholdV) and
// release when it falls (Input: below thresholdV - kEnvHysteresisV; M6: an Input level change counts once the comparator
// has read it for envInputDebounceFrames consecutive frames, so a converter's ringing after a step never flips it, while
// an input not delivered or not finite reads low at once); Grid starts at every grid point of the song
// position (beat crossing a whole number of divisions, within 1e-9 beat) while Live plays, the point at or just before
// the start, a locate or a step back included (any step back of a frame's worth of beats or more, so a loop of any length fires at
// its start when that is a point; a smaller one, reporting jitter, is ignored); a division edit rebases the grid at the
// current position (the next point of the new division fires, the edit itself never does). A trigger change (an edit,
// a bank swap) takes over from the running stage and level: Gate and Input read their level at once, without an edge
// (low: a release from the current level; high: an attack runs on, a decay, a release or idle moves from the current
// level to the sustain level in decayMs, from above or below, and sustains while it stays high; the next real edge
// counts as usual; M6: with in.manual a Gate or an Input envelope reads high, the gate or the input aside), Loop and
// Grid let the stage run on (Loop restarts when the decay ends, Grid waits for its next
// point). A start restarts the attack from the current level (no jump to 0). Then one frame of the stage: the attack
// rises at 1 / (attackMs x rate / 1000) per frame to u = 1 (from 0 it takes attackMs), the decay falls in decayMs to
// the sustain level (Gate, Input) or to 0 (Loop, Grid: Loop then attacks again, Grid idles), and below the sustain
// level (a sustain edit upwards) rises to it in decayMs, the sustain holds (an edit of the level moves to the new one
// in decayMs from the held level, up or down, without a retrigger; a curve edit keeps the held level), the release falls
// in releaseMs from wherever it began. Returns the volts.
double stepEnv(EnvState& s, const EnvSettings& e, const ModClock& c, const EnvInputs& in) noexcept RB_NONBLOCKING;

}  // namespace rackbridge
