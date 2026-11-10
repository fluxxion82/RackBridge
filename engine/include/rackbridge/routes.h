#pragma once
// M4 routes (design §3, §5): an ES-8 input's trimmed volts added to a destination the instance owns, evaluated per
// sample in the output IO cycle (Renderer). This header is the pure part: the route record and its units, the
// per-route chain (x amount + offset -> quantize with hysteresis -> slew -> fade gain), the bank main publishes for
// one instance (its routes and the destinations they reach), and the output algebra of design §3. M5 (design §3, §7):
// a route's source is an ES-8 input or one of the instance's generators (modulators.h), and a voice gains an Aux
// output, the destination VoiceAux; the bank carries the generators' settings and each voice's gate and Aux ports.
// Threads: normaliseRoute() and normaliseBank() on main (no allocation, so tests may call them anywhere); every
// RB_NONBLOCKING function on the io thread.
#include <array>
#include <cstdint>
#include "rackbridge/modulators.h"
#include "rackbridge/nonblocking.h"
#include "rackbridge/pitch.h"
#include "rackbridge/port_name.h"
#include "rackbridge/role_types.h"
#include "rackbridge/studio_limits.h"

namespace rackbridge {

inline constexpr int kEs8Inputs = 4;                 // v0.1's ES-8 inputs: the editor's wire numbers 1..4 (route_commands.h)
inline constexpr int kRouteInputs = kMaxDeviceInputs;  // M7: a route reads any input port of its device (device-local index)
inline constexpr int kMixerOutputs = 8;              // M7: a Mixer's output slots (design §6.4, §11.2: at most 8 outputs)
inline constexpr int kMaxRoutesPerInstance = 8;      // a Voice or CV instance (design §3)
inline constexpr int kMaxRoutesPerMixerOutput = 4;   // a Mixer instance, per claimed output
inline constexpr int kRouteBankCapacity = 32;        // 8 outputs x 4: a Mixer that claims every output
inline constexpr int kRouteVoices = 4;               // VoiceSettings::kMaxVoices (static_assert in routes.cpp)
inline constexpr int kRouteCvSlots = 8;              // CvSettings::kSlots
inline constexpr double kRouteFadeMs = 10.0;         // design §5: out and back in over 10 ms
inline constexpr double kQuantizeHysteresis = 0.15;  // semitones past the half-way point before the held note moves
inline constexpr double kMaxRouteAmount = 2.0;
inline constexpr double kMaxRouteSlewMs = 10000.0;

enum class RouteDest : uint8_t { None = 0, VoicePitch = 1, VoiceFine = 2, CvLevel = 3, Mixer = 4, VoiceAux = 5 };
enum class PitchMode : uint8_t { Calibrated = 0, Raw = 1 };
enum class RouteUnit : uint8_t { Semitones = 0, Volts = 1, Cents = 2, Percent = 3 };

// M5: a route's source (design §7). The ES-8 inputs keep M4's values 1..4, so every M4 path (the state's names, the
// commands, the editor's decode, the renderer's key) reads an input route as before; the instance's generators follow.
// Route::source holds one of these values as a byte. M7 (design §9.1): a source is an input of the instance's device
// (its device-local index: inputs 1..4 keep 1..4, inputs 5..24 take 9..28) or a generator (5..8, unchanged). In the
// instance state an input route's identity is its input port's name (Route::input); main resolves it to the index when it
// builds the bank (buildBank), so a state's source byte for an input route is only "an input" (In1 when unresolved).
enum class RouteSource : uint8_t { None = 0, In1 = 1, In2 = 2, In3 = 3, In4 = 4, Lfo1 = 5, Lfo2 = 6, Env1 = 7, Env2 = 8 };
inline constexpr int kRouteSources = 28;   // the highest valid value: input 24
// The device-local input index (0-based) a source reads, -1 for a generator or None; and back (0 outside 0..23).
constexpr int inputOfSource(uint8_t s) noexcept RB_NONBLOCKING { return s >= 1 && s <= 4 ? s - 1 : (s >= 9 && s <= 28 ? s - 5 : -1); }
constexpr uint8_t sourceOfInput(int i) noexcept RB_NONBLOCKING {
  return i >= 0 && i < 4 ? uint8_t(i + 1) : (i >= 4 && i < kRouteInputs ? uint8_t(i + 5) : uint8_t(0));
}
constexpr bool isInputSource(uint8_t s) noexcept RB_NONBLOCKING { return inputOfSource(s) >= 0; }
// The generator a source names, 0-based; -1 for any other source.
constexpr int lfoOfSource(uint8_t s) noexcept RB_NONBLOCKING { return s == 5 ? 0 : (s == 6 ? 1 : -1); }
constexpr int envOfSource(uint8_t s) noexcept RB_NONBLOCKING { return s == 7 ? 0 : (s == 8 ? 1 : -1); }

// A destination's unit (design §3's table): a contribution is volts x perVolt x amount + offset, in `unit`. span is
// what a 10 V input step moves at amount 1 (10 x perVolt): a route's slewMs is the time it takes to cross it.
struct UnitInfo {
  RouteUnit unit{RouteUnit::Volts};
  double perVolt{1.0};
  double maxOffset{10.0};   // the offset is clamped to [-maxOffset, maxOffset]
  double span{10.0};
};
// VoicePitch Calibrated: semitones, 12/V, +-120; VoicePitch Raw: volts, 1/V, +-10; VoiceFine: cents, 100/V, +-1200;
// CvLevel: percent of the slot's range, 10/V, +-100; Mixer and VoiceAux (M5): volts, 1/V, +-10. None reads as volts.
UnitInfo routeUnit(uint8_t dest, uint8_t mode) noexcept RB_NONBLOCKING;
inline UnitInfo routeUnit(RouteDest d, PitchMode m) noexcept RB_NONBLOCKING { return routeUnit(uint8_t(d), uint8_t(m)); }

// One route of an instance (design §3). Trivially copyable: it rides in a RouteBank.
struct Route {
  uint16_t id{0};                          // stable within the instance (saved state); 0 = empty
  uint8_t source{1};                       // a RouteSource: an input (1..4, 9..28: device-local), LFO 1..2 (5, 6), envelope 1..2 (7, 8)
  RouteDest dest{RouteDest::None};
  uint8_t index{0};                        // VoicePitch, VoiceFine, VoiceAux: voice 1..4, 0 = all voices; CvLevel: slot 1..8;
                                           // Mixer (M7): the output slot 1..8 (MixerSettings::outputPorts, RouteBank::mixerOutput)
  PitchMode mode{PitchMode::Calibrated};   // VoicePitch only
  bool quantize{false};                    // whole semitones with hysteresis: a Calibrated VoicePitch route only
  bool on{true};
  float amount{1.f};                       // -2..+2
  float offset{0.f};                       // in the destination's unit
  float slewMs{0.f};                       // 0 = none; the time to cross the unit's span
  PortName input{};                        // M7: an input route's input port ("es8.in1"), its persisted identity; empty otherwise
};

// Main. Clamps amount to +-kMaxRouteAmount, offset to +-maxOffset and slewMs to [0, kMaxRouteSlewMs]; a non-finite
// amount reads 1, offset and slew 0; quantize is cleared on anything but a Calibrated VoicePitch route; a mode other
// than Raw on VoicePitch reads Calibrated, and on another destination Calibrated. False (the route is unusable: the
// bank drops it) for id 0, a source outside 1..kRouteSources, an unknown destination or None, or an index outside its
// destination's range (Mixer: slot 1..kMixerOutputs). M7: a generator route's input name is cleared.
bool normaliseRoute(Route& r) noexcept RB_NONBLOCKING;

// The widest offset bound of any unit (VoiceFine's +-1200 cents): routeFloat()'s bound for an offset of any destination.
inline constexpr double kMaxRouteOffset = 1200.0;

// Main: a route's amount, offset or slewMs read as a double (a command, the saved state) as the float the Route holds,
// clamped to [-bound, bound] in double first, so a finite value beyond float range lands on the bound instead of
// overflowing to infinity (which normaliseRoute() would read as non-finite: its default). Bounds: kMaxRouteAmount,
// kMaxRouteOffset, kMaxRouteSlewMs; normaliseRoute() then applies the field's own range. A non-finite value reads NaN.
float routeFloat(double v, double bound) noexcept RB_NONBLOCKING;

// One instance's routes and the outputs they reach, as main builds it from the instance's claims (design §3). The
// Renderer reads it on the io thread while it is published (IoCore::publishRoutes: main never writes the buffer the io
// thread uses). Trivially copyable, about 2.8 KB.
struct RouteBank {
  uint32_t generation{0};   // the bridge generation the ports were claimed under (RoleSettings::generation)
  uint32_t revision{0};     // the lease they were granted under: an output this revision does not lease gets nothing
  bool resetState{false};   // a recall (state load, preset): every route restarts (slew and quantizer) and fades in
  int voices{0};            // "all voices" reaches voices 1..voices (0..4)
  struct Voice {
    int8_t out{-1};                           // the voice's pitch port, ES-8 out index 0..7; -1: none
    bool useTable{false};
    bool calibrating{false};                  // M3: the calibrator owns the pitch; its routes are held at zero
    std::array<float, kTableNotes> table{};   // CalibrationTable::filled().cv when useTable
    int8_t gate{-1};                          // M5: the voice's gate port, a port ordinal 0..15 (portOrdinal: ES-8 outs, then ES-5 gates); -1: none
    int8_t aux{-1};                           // M5: the voice's Aux port, ES-8 out index 0..7; -1: none
  };
  std::array<Voice, kRouteVoices> voice{};
  struct Cv {
    int8_t out{-1};                           // the slot's port, ES-8 out index 0..7; -1: none
    CvRangeMode range{CvRangeMode::Zero5};
  };
  std::array<Cv, kRouteCvSlots> cv{};
  std::array<int8_t, kMixerOutputs> mixerOutput{{-1, -1, -1, -1, -1, -1, -1, -1}};   // M7: per output slot, the ES-8 out index 0..7 this Mixer holds there; -1: none
  ModSettings mod{};                          // M5: the instance's LFOs and envelopes (design §7: settings ride in the bank)
  std::array<Route, kRouteBankCapacity> routes{};
  int count{0};
};

// Main. voices clamped to 0..4, an out, aux or Mixer output outside -1..7 and a gate outside -1..15 read -1, the
// generators' settings normalised (normaliseMod), every route normalised; then, in order, a route is
// dropped when normaliseRoute refuses it, its id repeats an earlier one's, it is a Mixer route on a slot the bank
// does not mix, or it would exceed its count (Mixer: 4 per slot; any other: 8 in all). The kept routes stay in
// order, packed at the front. Returns how many were dropped.
int normaliseBank(RouteBank& b) noexcept RB_NONBLOCKING;

// The route's state on the io thread: the Renderer keeps one per route of a published bank.
struct RouteState {
  double target{0.0};     // the latest x (quantized), in the destination's unit
  double value{0.0};      // slewed toward target
  double gain{0.0};       // the fade, 0..1
  double held{0.0};       // the quantizer's note
  bool haveHeld{false};
  bool primed{false};     // value started at the first valid sample (a new route never slews up from 0)
  // M6 (fable round 1 #2): the amount and offset in force, which move to the route's over kRouteFadeMs when an edit
  // changes them (a knob dragged at 30 Hz), so an edit ramps instead of stepping. A new route starts at its own.
  double amount{0.0}, offset{0.0};
  double amountStep{0.0}, offsetStep{0.0};
  float amountTo{0.f}, offsetTo{0.f};   // the route's values the ramp runs to
  int32_t rampLeft{0};                  // frames of the ramp still to run
  bool ramped{false};                   // amount and offset taken from the route at least once
};

// x = volts x perVolt x amount + offset.
double routeInput(const Route& r, const UnitInfo& u, double volts) noexcept RB_NONBLOCKING;
// Whole semitones with hysteresis: the first call holds round(x); the held note moves to round(x) only once x is more
// than 0.5 + kQuantizeHysteresis away from it. Returns the held note.
double quantizeSemitones(double x, double& held, bool& haveHeld) noexcept RB_NONBLOCKING;
// Per-frame steps at a device rate: the slew step for a route (0: none, the value jumps) and the fade step (10 ms).
double routeSlewStep(const UnitInfo& u, double slewMs, double sampleRate) noexcept RB_NONBLOCKING;
double routeFadeStep(double sampleRate) noexcept RB_NONBLOCKING;
// One frame of the chain. valid: the route's input delivered this frame (volts is its trimmed sample); while it is not,
// the target holds. sound: the gain's target is 1 (else 0). Returns the contribution, value x gain, in the unit. M6: x
// uses the amount and offset in force (RouteState), which ramp to the route's over the fade's frames after an edit.
double stepRoute(RouteState& s, const Route& r, const UnitInfo& u, bool valid, double volts, double slewStep, double fadeStep,
                 bool sound) noexcept RB_NONBLOCKING;

// What the routes onto one output add up to this frame (design §3: routes onto one destination add).
struct OutputSums {
  double notes{0.0};     // semitones: calibrated pitch routes plus fine routes / 100
  double volts{0.0};     // raw pitch routes, or a Mixer's sum
  double percent{0.0};   // CV slot routes, percent of the slot's range
};
// The slot's range as fractions of full scale (cvFraction's ends): Pm5 -0.5..0.5, Zero5 0..0.5, Zero10 0..1, Pm10 -1..1.
void cvRangeBounds(CvRangeMode m, double& lo, double& hi) noexcept RB_NONBLOCKING;
// The output algebra (design §3); clipped is set when a clamp changed the value (the clip light), else left alone. A
// NaN reaching a clamp is never written: it reads 0 and sets clipped.
// Voice with a table: table(note + notes) + scale x volts / 10, clamped to full scale; no offset (a table value
// already bypasses the output trim).
float pitchThroughTable(const std::array<float, kTableNotes>& table, double note, const OutputSums& s, float scale,
                        bool& clipped) noexcept RB_NONBLOCKING;
// Voice on Linear: scale x (clamp(linear(note + notes)) + volts / 10) + offset, clamped (the Linear level clamped to
// full scale first, as the renderer clamps the producer's level: either clamp sets `clipped`).
float pitchLinear(double note, const OutputSums& s, float scale, float offset, bool& clipped) noexcept RB_NONBLOCKING;
// CV slot: the slot's level plus percent of its range, clamped to the range, then the output trim, clamped.
float cvSlotLevel(double level, const OutputSums& s, CvRangeMode range, float scale, float offset,
                  bool& clipped) noexcept RB_NONBLOCKING;
// Mixer, and a voice's Aux output (M5, design §3: "as the Mixer"): scale x volts / 10 + offset, clamped.
float mixerLevel(const OutputSums& s, float scale, float offset, bool& clipped) noexcept RB_NONBLOCKING;

}  // namespace rackbridge
