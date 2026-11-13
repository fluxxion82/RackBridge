#pragma once
// The render thread's per-block pipeline after BlockProducer (design §4, §5, §9): pops the newest RoleSettings from
// the settings ring (main → render), drains this block's MIDI from the MIDI ring (ProcessMidiMsg → render), sorts it
// by offset, runs the VoiceProducer and the CvProducer, and pushes their commands on the render ring. It holds state
// across blocks (the producers, the latest settings, an owed Silence and resync); no allocation, no locks; noexcept
// RB_NONBLOCKING, verified with -Werror=function-effects. Owned by the
// plug-in, render thread only; the counters are atomics main reads for the snapshot. Bounded per block: at most
// kMaxSettingsPops settings and kMaxMidiPops events are popped, so a producer that never stops pushing cannot
// hold the render thread.
#include <array>
#include <atomic>
#include <cstdint>
#include "rackbridge/bridge/cv_producer.h"
#include "rackbridge/bridge/io_core.h"   // RenderRing
#include "rackbridge/bridge/nonblocking.h"
#include "rackbridge/bridge/role_settings.h"
#include "rackbridge/bridge/voice_producer.h"
#include "rackbridge/live_timeline.h"
#include "rackbridge/spsc_ring.h"

namespace rackbridge::bridge {

using SettingsRing = SpscRing<RoleSettings, 4>;   // three usable entries
using MidiRing = SpscRing<MidiEvent, 512>;

class BlockAssembler {
public:
  struct Input {
    uint32_t instanceId{0};
    uint32_t generation{0};
    uint64_t hostNanos{0};
    int32_t cycleOffset{0};
    bool offline{false};
    bool resetPending{false};
    bool lifted{false};        // the first real-time block after a suspension (SuspensionGate::Action::Lift): a Silence goes first
    // M7 Task 12b (voice_producer.h): `held`, a block held for Live's timeline (offline too): the voice producer follows
    // the notes and pushes nothing; `resound`, the lift that ends such a hold: after this block's Silence the notes
    // still held sound again, by one bounded path whatever else the block brings (a host reset, a gap, a new MIDI
    // epoch or an owed resync forgets the notes from before the block; its own MIDI still counts: voice_producer.h).
    bool held{false};
    bool resound{false};
    // M7 Task 12b: the instance's blocks stopped for a while (BlockGap): a timeline hold's following ends (the notes it kept
    // are forgotten: a note-off may be lost); M7 Task 12d: on a normal block nothing changes (the notes keep sounding).
    bool gap{false};
    // M7 Task 12b: the plug-in's MIDI epoch, loaded before this block's drain; every dropped event (a bypass, a full ring)
    // starts a new one, and each queued event carries the epoch it was queued in. The block's epoch is the newest of the
    // last one applied, this and the drained events' (an event of a newer epoch discards the events drained before it):
    // a queued event of an older epoch is discarded (queued before a drop, whose note-off may be among the dropped), and
    // a newer epoch, once applied, resyncs the producers as a gap does, before its first event and exactly once.
    uint64_t midiEpoch{0};
    // Phase D fixes D: IoCore::cuts(instanceId) read this block (Bridge::cutsOf): a value other than the last one acted on
    // means the io thread cut the instance (an anomaly: io_core.h): a Silence and a restating resync are owed, as after a
    // refused push, so the producers forget what was cut and state every configured gate low. Phase D fixes E: the caller
    // reads it ONCE, at the block's start before any producer runs (the BlockProducer's commands carry the same value),
    // and every command this block pushes carries it (Command::cutGeneration): the io thread's fence.
    uint32_t cuts{0};
    int octave{0};
    double fineCents{0.0};
    double bendRange{2.0};
    std::array<double, CvSettings::kSlots> cvValues{};   // the CV 1..8 parameters as 0..1
    // M7 phase D: a foreign engine's block (design §8.3): every timed command is stamped with stampAtHost(live,
    // liveSample, deltaNanos) before its push; nullptr on Live's own device (cycleOffset as before). A stamped block is
    // held, so its push is bounded by alignment.h's kHeldCommandsPerBlock (review round 1: the voice producer's cap).
    const LiveCycle* live{nullptr};
    int64_t liveSample{0};
    int64_t deltaNanos{0};
  };
  struct Result { int pushed{0}; int failed{0}; };   // failed: render-ring pushes refused (the caller counts them on the bridge)
  static constexpr int kMaxSettingsPops = 4;
  static constexpr int kMaxMidiPops = 512;

  Result process(const Input& in, SettingsRing& settings, MidiRing& midi, RenderRing& ring) noexcept RB_NONBLOCKING;

  // main (snapshot)
  uint32_t midiOverflow() const noexcept { return midiOverflow_.load(std::memory_order_relaxed); }   // events a block could not hold
  uint32_t overflow() const noexcept { return overflow_.load(std::memory_order_relaxed); }           // VoiceBlockOutput::overflow, summed
  int activeVoices() const noexcept { return activeVoices_.load(std::memory_order_relaxed); }      // sounding notes (1 in unison Mono), not pairs

private:
  friend struct BlockAssemblerTestAccess;   // M7 Task 12e: tests turn the re-sound on (voice_producer.h, kResoundAtLift)
  VoiceProducer voice_;
  CvProducer cv_;
  RoleSettings settings_{};
  bool haveSettings_{false};
  bool silencePending_{false};   // a Silence owed since a lift or a refused voice command: pushed first, before anything else
  bool resyncOwed_{false};       // the producers resync (resetPending) in the block whose Silence lands
  MidiBlock midi_{};
  uint64_t midiEpoch_{0};        // M7 Task 12b: the MIDI epoch last applied (Input::midiEpoch)
  uint32_t cutsSeen_{0};         // phase D fixes D: Input::cuts last acted on
  std::atomic<uint32_t> midiOverflow_{0}, overflow_{0};
  std::atomic<int> activeVoices_{0};
};

}  // namespace rackbridge::bridge
