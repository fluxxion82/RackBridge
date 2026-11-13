#pragma once
#include <cstdint>
#include <type_traits>
#include "rackbridge/port_set.h"
#include "rackbridge/ports.h"

namespace rackbridge {

// Render-ring commands (producer: the host's audio thread) are stamped either with a device sample
// (dueSample, when hostNanos == 0) or with the host (mach) time at which the host rendered the block
// (hostNanos + cycleOffset); the bridge turns the latter into a device sample on the io thread
// (Task 7). Transport is an anchor: applied in due order, never "late". SetCv/SetGate are deadlines:
// a due sample already rendered applies at the next buffer start and counts as late. Control-ring
// commands (producer: the main thread; ClockPorts, and a stop Transport on deactivation) have no
// due time: they apply at the start of the next IO buffer.
// SetLease (control ring, no due time): the ports the sender may drive from now on (M7: `ports`, a PortSet of port
// ordinals, portOrdinal()) and the revision of that grant. A new lease starts from all ports: an unleased instance (no
// lease, or only the empty one: mask 0 and revision 0) is treated as leasing everything. The renderer zeroes the
// levels the sender still owns on the ports that leave its lease (never another owner's level) and drops the
// sender's clock flags and pending rises there; it drops every pending SetCv/SetGate of the sender whose revision is
// not the new one; and it takes every port in portMask from every unleased other instance: out of their clock
// entries' flags, and their level and pending rise on it are cleared. Another leased instance's lease is never
// modified: an overlap fences both on that port until the earlier holder's own shrink removes it (the plug-in's
// registry order pushes that shrink before the newer grant). A SetCv, SetGate or ClockPorts the leases refuse (the
// port is leased to another instance, or the sender holds a lease and the command's revision is not the lease's or
// its port is outside it) counts in Stats::fenced; a ClockPorts naming a port that drives another instance's live
// clock counts in Stats::refused. The plug-in stamps every
// command with the revision of the settings it was built from and pushes new settings only once the renderer reports
// the lease (IoCore::leaseRevision), so a command built from older settings never lands on a port after the port
// changed hands or meaning, whichever ring the io thread drains first (Task 5, design §9, §14).
// Silence (render ring): applied when drained, never queued; the io thread calls silenceInstance(sender) for it. The
// render thread pushes it on the first block after a suspension (an export, a bypass), so a gate command that was
// pushed before the suspension and is still pending is dropped, in ring order, before the new block's commands.
// SetRoutes (control ring, M4): the instance's route bank changes (IoCore::publishRoutes). Main copies the bank into the
// slot's free buffer and pushes this; the io thread, when it drains it, hands the renderer that buffer
// (Renderer::setRoutes) and acknowledges the sequence. portMask: the buffer (0 or 1); invalidationStamp: the
// publication's sequence; revision: the lease the bank was built under (the renderer adds a route to an output only
// while that grant leases it). Never queued (the renderer drops a queued one, like Silence); applyNow ignores it.
// ModTrigger (control ring, M6): the editor's Trigger buttons, as a whole: flags bit n = envelope n+1's button is held
// (a Gate envelope's every voice copy and an Input envelope read high while it is). Applied at drain time (applyNow);
// never queued. Each press and release sends the whole state, so a lost command never leaves a button stuck.
enum class CommandType : uint8_t { None = 0, Transport, ClockConfig, ClockPorts, SetCv, SetGate, SetLease, Silence, SetRoutes, ModTrigger,
                                   SetGatePorts };
// Phase D fixes E: SetGatePorts (control ring, main, right before the SetLease of the same revision): `ports` = the ports
// of that grant whose current role is a gate (the identity every discard cleanup lowers: Renderer::silenceInstance),
// `revision` = the grant's. A SetLease of another revision than the last SetGatePorts names no gate.

enum class ClockRate : uint8_t { Quarter = 1, Eighth = 2, Sixteenth = 4, ThirtySecond = 8, Ppqn24 = 24, Ppqn48 = 48 };

// M7 phase D (design §8.3, "commands carry host time"): how a render-ring command with hostNanos != 0 is timed.
// Cycle: hostNanos is when the host rendered the block and cycleOffset the frames from the IO cycle's first sample (the
// same-device path: the io thread maps hostNanos onto its cycle anchor). DueHost: hostNanos is the host time at which
// the command is due (Live's sample mapped through Live's timeline, plus the alignment Δ); cycleOffset is 0 and
// ignored; the io thread converts it with its own newest cycle (CycleAnchor::sampleAtHost).
enum class TimeBase : uint8_t { Cycle = 0, DueHost = 1 };

constexpr bool isDeadline(CommandType t) { return t == CommandType::SetCv || t == CommandType::SetGate; }

// Command::flags, per type. ClockPorts: bit0 clock valid, bit1 run valid, bit2 reset valid. SetCv: bit0 raw (the
// value is a calibration-table fraction; the renderer skips the per-output trim), bit1 a calibration level (M3: the
// io thread discards it for a suspended instance, for one suspended since main stamped it in portMask, or for one
// whose calibration levels main invalidated since it stamped invalidationStamp (an abort), instead of applying it;
// the renderer ignores the bit), bit2 a voice's pitch (M4: ppq carries the fractional note, pitchNote(), the value was
// computed from, so the renderer can add calibrated route semitones before the table). SetGate: bit0 retrigger (the
// gate goes low at dueSample and high again 1 ms later, counted at the device rate by the renderer). Transport (M5):
// bit0 the io core's own stop for a suspended slot, which carries no host numbers (ppq and tempo are the defaults), a
// running Transport the renderer's holdTransports() stopped while it was pending, and a deactivated plug-in's stop
// while Live plays (BlockProducer): Live did not stop. The clock ignores the bit; a route entry's generators stop at
// their last numbers (the last tempo, design §9) and stay held.
inline constexpr uint8_t kSetCvRaw = 1;
inline constexpr uint8_t kSetCvCalibration = 2;
inline constexpr uint8_t kSetCvPitch = 4;
inline constexpr uint8_t kSetGateRetrigger = 1;
inline constexpr uint8_t kTransportHold = 1;

// Trivially copyable, standard layout (default member initializers make it non-trivial, which is fine
// for the ring). The bridge fills instanceId when it moves a command from an instance's ring to the renderer
// and drops a command whose generation is not the device's current one (a restart changed the timeline).
struct Command {
  CommandType type{CommandType::None};
  uint8_t flags{0};
  uint8_t running{0};        // Transport
  ClockRate rate{ClockRate::Ppqn24};   // ClockConfig, ClockPorts
  uint16_t portMask{0};      // SetCv with kSetCvCalibration (M3): the stamp, the low 16 bits of IoCore::suspensions(id) when
                             // main pushed it; SetRoutes: the buffer (M7: a SetLease's ports moved to `ports`)
  TimeBase timeBase{TimeBase::Cycle};   // M7: how hostNanos is read (above); in former padding: sizeof(Command) unchanged
  int32_t cycleOffset{0};    // frames from the IO cycle's first sample to this block's first sample (with hostNanos)
  uint32_t instanceId{0};
  uint32_t generation{0};    // bridge generation the producer saw
  uint32_t revision{0};      // SetLease: the grant's revision; SetCv, SetGate, ClockPorts: the revision of the settings they were built from
  PortId port{};             // SetCv / SetGate target; ClockPorts: clock port
  PortId port2{};            // ClockPorts: run port
  PortId port3{};            // ClockPorts: reset port
  // Phase D fixes E: the instance's cut generation (IoCore::cuts, low 16 bits) its render thread read at the start of the
  // block that made this command (one read before any producer runs); the io thread drops a DueHost command of an older
  // one (a cut since). In the former padding after port3: sizeof(Command) is unchanged.
  uint16_t cutGeneration{0};
  int64_t dueSample{0};      // device sample (used when hostNanos == 0)
  uint64_t hostNanos{0};     // AudioConvertHostTimeToNanos(mach time) when the host rendered the block; 0 = use dueSample
  double ppq{0};             // Transport; SetCv with kSetCvPitch: the note
  double tempo{120.0};       // Transport
  double pulseWidthMs{5.0};  // ClockConfig, ClockPorts; the renderer converts to frames at the device rate
  double slewMs{0.0};        // SetCv: milliseconds for a full-scale change; 0 = step
  float value{0.f};          // SetCv: fraction of full scale; SetGate: 0 or 1
  // SetCv with kSetCvCalibration (M3): IoCore::calibrationInvalidations(id) when main pushed it; the io thread drops
  // the level when the count moved since (an abort's invalidateCalibrationLevels). Ignored by every other command.
  // In the struct's former tail padding: sizeof(Command) is unchanged.
  uint32_t invalidationStamp{0};
  PortSet ports{};           // M7: SetLease: the ports of the grant (design §6.4: Command grows by 16 bytes)
};

static_assert(std::is_trivially_copyable_v<Command>);
static_assert(sizeof(Command) == 104, "M7: timeBase sits in padding; PortSet added 16 bytes (design §6.4)");
static_assert(std::is_standard_layout_v<Command>);

}  // namespace rackbridge
