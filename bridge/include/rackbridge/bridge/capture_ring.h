#pragma once
// Direct capture (design §9.3): the ring a CaptureHub device's input-only IOProc writes and RackBridge Input's render
// threads read, and each reader's drift controller. One writer (the device's capture proc), any number of readers,
// each with its own position: the writer never waits for a reader, a reader it laps resynchronizes and counts it.
// Every input channel the device has (up to kCaptureChannels) is kept, interleaved, as float32 full-scale fractions.
// Header-only and free of CoreAudio, so RackBridge Input's pure tests compile it (tests/run_input_effect.sh).
//
// Threads:
//  - main (no proc running): the constructor (the only allocation), open(), close().
//  - capture (the HAL's io thread of that device): begin(), put(), end(), badCycle(): no allocation, no locks.
//  - a device listener: setLost(), setBufferFrames().
//  - render (any number of readers): every const accessor and CaptureReader::read(): no allocation, no locks.
// Memory order. Samples: begin() announces the frames about to be overwritten (writing_) before any slot is stored;
// end() publishes them (written_, release). A reader takes written_ (acquire) before it copies and writing_ (after an
// acquire fence) once it has copied: a frame f it copied is good while writing_ <= f + frames(). Slots are
// std::atomic<float> with relaxed access, so a slot the writer and a reader touch at once is not a data race (TSan).
// Stream metadata (channels, rate, epochStart): open() publishes it as a seqlock on generation_ (odd while open()
// runs). A reader takes the generation first, then the counters and the samples, and checks the generation again
// after its last copy (stable()); a reopen anywhere in between discards the block (silence) and the reader re-primes.
// incarnation() is unique per ring object in the process, so a ring constructed at a freed ring's address is never
// taken for it.
#include <algorithm>
#include <atomic>
#include <cstdint>
#include <memory>
#include "rackbridge/nonblocking.h"

namespace rackbridge::bridge {

inline constexpr uint32_t kCaptureChannels = 32;               // device input channels kept (the rest are not captured)
inline constexpr uint32_t kCaptureFrames = 1u << 15;           // 32768 frames (4 MiB a device): 683 ms at 48 kHz
inline constexpr uint32_t kMaxCaptureCycle = 4096;             // a larger device buffer is refused (the hub)
inline constexpr uint32_t kMaxReadBlock = kMaxCaptureCycle;    // a reader's block; the plug-in refuses larger host blocks
// 19a-R3: how long a reader holds the last value while its stream delivers nothing (an underrun, then priming, or a
// device whose proc stopped being called): 250 ms of the stream's rate, at least 2 x target (a normal re-prime after an
// underrun takes up to one target). Past it the reader plays silence (Stalled) until the stream delivers again.
inline constexpr double kHoldBoundSeconds = 0.25;

enum class RingState : uint8_t { Closed, Running, Lost };

// A capture device as the hub reports it (capture_hub.h CaptureDeviceStatus), here so RackBridge Input's pure texts
// name it without CoreAudio. Closed: not opened yet (or no reference); Missing: no device with that UID; Lost: it
// vanished, or its rate, inputs, format or buffer changed while running; Refused: it cannot be captured (hogged, not
// float32, a buffer past kMaxCaptureCycle, the stream usage, the proc); Denied: Live's microphone access is denied or
// restricted; Asking (19a-R2): not determined yet, macOS's prompt asked for and nothing started (the ring is never
// Running: render plays literal 0 V); Disabled: RACKBRIDGE_NO_DEVICE. Every state but Running and Disabled is retried
// every 2 s; Asking and Denied open at the first permission check after a grant.
enum class CaptureDeviceState : uint8_t { Closed, Running, Lost, Missing, Refused, Denied, Disabled, Asking };
// The hub's errors for Denied (with how to allow it) and Asking (its texts are otherwise built where the device's name
// is known).
inline constexpr const char* kMicrophoneDenied =
    "microphone access for Live is denied or restricted: allow Live in System Settings > Privacy & Security > Microphone";
inline constexpr const char* kMicrophoneAsking = "asking for microphone access for Live (answer macOS's prompt)";

class CaptureRing {
public:
  // Main. `frames` is a power of two; production's kCaptureFrames holds the worst case (the static_assert below the
  // drift parameters); tests pass smaller rings.
  explicit CaptureRing(uint32_t frames = kCaptureFrames)
  : frames_(frames), mask_(frames - 1), incarnation_(nextIncarnation()),
    data_(new std::atomic<float>[size_t(frames) * kCaptureChannels]()) {}
  CaptureRing(const CaptureRing&) = delete;
  CaptureRing& operator=(const CaptureRing&) = delete;

  // Main, no proc running: a new capture of `channels` device channels (those past kCaptureChannels are dropped) at
  // `rate` with `bufferFrames` per cycle. The generation moves (odd while this runs, then even), so every reader
  // rejoins: what it read before belongs to another stream. written() keeps counting; epochStart() marks where this
  // stream began.
  void open(uint32_t channels, double rate, uint32_t bufferFrames) noexcept {
    const uint32_t g = generation_.load(std::memory_order_relaxed);
    generation_.store(g + 1, std::memory_order_relaxed);   // odd: being reopened
    std::atomic_thread_fence(std::memory_order_release);
    channels_.store(std::min(channels, kCaptureChannels), std::memory_order_relaxed);
    rate_.store(rate, std::memory_order_relaxed);
    bufferFrames_.store(bufferFrames, std::memory_order_relaxed);
    epochStart_.store(written_.load(std::memory_order_relaxed), std::memory_order_relaxed);
    state_.store(RingState::Running, std::memory_order_relaxed);
    generation_.store(g + 2, std::memory_order_release);
  }
  void close() noexcept { state_.store(RingState::Closed, std::memory_order_release); }   // main, after the proc stopped
  void setLost() noexcept { state_.store(RingState::Lost, std::memory_order_release); }   // a listener
  void setBufferFrames(uint32_t n) noexcept { bufferFrames_.store(n, std::memory_order_relaxed); }

  // Capture thread: one cycle of `n` frames (n <= kMaxCaptureCycle): begin, put every kept channel of every frame, end.
  uint64_t begin(uint32_t n) noexcept RB_NONBLOCKING {
    const uint64_t w = written_.load(std::memory_order_relaxed);
    writing_.store(w + n, std::memory_order_relaxed);
    std::atomic_thread_fence(std::memory_order_release);   // the announcement before any slot it covers is stored
    return w;
  }
  void put(uint64_t frame, uint32_t channel, float v) noexcept RB_NONBLOCKING {
    data_[size_t(frame & mask_) * kCaptureChannels + channel].store(v, std::memory_order_relaxed);
  }
  void end(uint32_t n) noexcept RB_NONBLOCKING {
    written_.store(written_.load(std::memory_order_relaxed) + n, std::memory_order_release);
  }
  void badCycle() noexcept RB_NONBLOCKING { badCycles_.fetch_add(1, std::memory_order_relaxed); }

  // Any thread.
  uint32_t frames() const noexcept RB_NONBLOCKING { return frames_; }
  uint64_t incarnation() const noexcept RB_NONBLOCKING { return incarnation_; }
  uint32_t generation() const noexcept RB_NONBLOCKING { return generation_.load(std::memory_order_acquire); }
  // True while no open() ran since generation() returned `g` (after everything the caller read).
  bool stable(uint32_t g) const noexcept RB_NONBLOCKING {
    std::atomic_thread_fence(std::memory_order_acquire);
    return generation_.load(std::memory_order_relaxed) == g;
  }
  uint64_t written() const noexcept RB_NONBLOCKING { return written_.load(std::memory_order_acquire); }
  uint64_t writing() const noexcept RB_NONBLOCKING {
    std::atomic_thread_fence(std::memory_order_acquire);   // after the slots a reader copied
    return writing_.load(std::memory_order_relaxed);
  }
  float at(uint64_t frame, uint32_t channel) const noexcept RB_NONBLOCKING {
    return data_[size_t(frame & mask_) * kCaptureChannels + channel].load(std::memory_order_relaxed);
  }
  uint32_t channels() const noexcept RB_NONBLOCKING { return channels_.load(std::memory_order_relaxed); }
  double rate() const noexcept RB_NONBLOCKING { return rate_.load(std::memory_order_relaxed); }
  uint32_t bufferFrames() const noexcept RB_NONBLOCKING { return bufferFrames_.load(std::memory_order_relaxed); }
  uint64_t epochStart() const noexcept RB_NONBLOCKING { return epochStart_.load(std::memory_order_relaxed); }
  RingState state() const noexcept RB_NONBLOCKING { return state_.load(std::memory_order_acquire); }
  uint32_t badCycles() const noexcept { return badCycles_.load(std::memory_order_relaxed); }

private:
  static uint64_t nextIncarnation() noexcept {   // main (constructors only)
    static std::atomic<uint64_t> next{0};
    return next.fetch_add(1, std::memory_order_relaxed) + 1;
  }
  const uint32_t frames_, mask_;
  const uint64_t incarnation_;
  std::unique_ptr<std::atomic<float>[]> data_;
  std::atomic<uint64_t> written_{0}, writing_{0}, epochStart_{0};
  std::atomic<uint32_t> channels_{0}, bufferFrames_{0}, generation_{0}, badCycles_{0};
  std::atomic<double> rate_{0.0};
  std::atomic<RingState> state_{RingState::Closed};
};

// The drift controller's numbers (design §9.3, "two clocks"). The reader keeps its position `target` frames behind the
// writer: the design's 2 x max(host block H, device buffer D) = 2M, raised to H + D + 3M/8 where H and D are close.
// The fill a reader sees at its block start moves in steps of one device buffer (a delivery lands just before or just
// after it), so a block needs H + D frames above the band's lower edge, plus the delivery jitter (M/4 allowed): with
// H = D, 2M would leave nothing. It corrects by one frame when its smoothed fill leaves target +- band, band = M/8.
// The smoothing's time constant is 64M frames (19a-R5: over 8M the spread the D staircase and the delivery jitter leave
// in the smoothed fill reached the band, so the controller corrected both ways, 4-17 times the drift; over 64M the
// corrections go the drift's way. The lag it adds is ppm x 64M frames, 52 frames at 200 ppm and M = 4096, well inside
// the band). A correction is one frame dropped at a block's end (a skip) or the block's last frame played twice (a
// repeat), at most one per block: an edge moves by one sample, a high or low phase shrinks or grows by one sample, so
// phases of at least 2 samples all survive; a 1-sample phase can be dropped by a skip.
struct DriftParams {
  uint32_t target{0};
  uint32_t band{0};
  double alpha{1.0};   // the fill's smoothing per block
};
constexpr DriftParams driftParams(uint32_t hostBlock, uint32_t deviceBuffer) noexcept RB_NONBLOCKING {
  const uint32_t m = std::max(std::max(hostBlock, deviceBuffer), 16u);
  DriftParams p;
  p.target = std::max(2 * m, hostBlock + deviceBuffer + 3 * m / 8);
  p.band = std::max(m / 8, 4u);
  p.alpha = std::min(1.0, double(std::max(hostBlock, 1u)) / double(64 * m));
  return p;
}
// 19a-R4: the fill at a block start reaches target + band + D (a delivery lands just after the reader's sample, then
// the band's edge), and the proc's next cycle overwrites up to D frames ahead of the writer: the ring holds twice that
// at the largest block and buffer (H = D = 4096: 2 x 14336 = 28672), so no copy is ever lapped by a normal cycle.
static_assert(2 * (driftParams(kMaxReadBlock, kMaxCaptureCycle).target + driftParams(kMaxReadBlock, kMaxCaptureCycle).band +
                   kMaxCaptureCycle) <= kCaptureFrames,
              "the capture ring must hold twice the fill a reader can see plus one device cycle");

// What a reader did, counted (render writes, main reads; relaxed).
struct DriftCounters {
  std::atomic<uint32_t> skips{0};       // a frame dropped: the fill was above target + band
  std::atomic<uint32_t> repeats{0};     // a frame played twice: the fill was below target - band
  std::atomic<uint32_t> underruns{0};   // fewer frames than the block: the last value held, then primed to the target
  std::atomic<uint32_t> overruns{0};    // the fill past 2 x target (the reader stalled): jumped to the target
  std::atomic<uint32_t> laps{0};        // the writer overwrote frames the reader was copying: held, rejoined
  std::atomic<uint32_t> joins{0};       // (re)started at the target: a new source, ring or stream, after refused blocks
  std::atomic<uint32_t> reopened{0};    // a reopen raced a block: the block was silence, the reader re-primed
  std::atomic<uint32_t> stalls{0};      // the stream delivered nothing past the hold bound: silence until it delivers
};

// The stream a read used, all of one generation (the read validated it after its last copy): what the caller admits
// the block against (its rate against the host's, the channel against the device's inputs, the state).
struct StreamView {
  double rate{0.0};
  uint32_t channels{0};
  RingState state{RingState::Closed};
};

// One reader's position and drift controller: RackBridge Input keeps one per instance (render-owned state, the
// counters and the last fill readable from main). One read() is one host block: one controller decision, one
// generation, however many frames (up to kMaxReadBlock; the plug-in refuses larger host blocks).
class CaptureReader {
public:
  enum class Result : uint8_t {
    Played,    // n frames of the stream (possibly one skipped or repeated)
    Priming,   // waiting for the stream to hold the target: the last value held (0 on a new stream or ring)
    Underrun,  // the stream ran dry inside this block: the last value held for the missing frames
    Resync,    // an overrun (jumped to the target, then played) or a lap (held; the next block rejoins)
    Discarded, // a reopen raced this block, or a channel the ring does not keep: silence
    Stalled,   // nothing new past the hold bound (kHoldBoundSeconds): silence, still waiting for the stream
  };

  // Render. `n` (1..kMaxReadBlock) frames of `channel` (0-based) into `out`, the whole host block. `hostBlock` is the
  // host's block size (the largest it announced). `view` receives the stream the samples came from (one generation);
  // the caller admits the block against it (rate, channels, state) and plays 0 V otherwise. `Ring` is CaptureRing (a
  // template only so a test can interpose on its accessors).
  template <class Ring, class T>
  Result read(const Ring& ring, uint32_t channel, uint32_t n, uint32_t hostBlock, T* out, StreamView& view) noexcept RB_NONBLOCKING {
    view = StreamView{};
    const uint32_t gen = ring.generation();
    const DriftParams p = driftParams(hostBlock, ring.bufferFrames());
    target_.store(p.target, std::memory_order_relaxed);
    // The reader's identity is the ring, its stream and the channel (gate F #2): another channel of the same stream is
    // another signal, so a sample held for one (an underrun's priming) never plays through the other's trim.
    if (!joined_ || ring.incarnation() != incarnation_ || gen != generation_ || channel != channel_) {   // another source
      if (incarnation_ != ring.incarnation() || generation_ != gen || channel != channel_) forget();   // nothing carries over
      joined_ = false;
      priming_ = false;
      incarnation_ = ring.incarnation();
      generation_ = gen;
      channel_ = channel;
    }
    const uint32_t channels = ring.channels();
    const double rate = ring.rate();
    const RingState state = ring.state();
    const uint64_t w = ring.written();
    const uint64_t start = ring.epochStart();
    if ((gen & 1u) != 0 || !ring.stable(gen)) return discard(out, n);   // metadata of one open() only
    view.rate = rate;
    view.channels = channels;
    view.state = state;
    stallBound_ = std::max(uint64_t(std::max(rate, 0.0) * kHoldBoundSeconds), 2 * uint64_t(p.target));
    if (channel >= channels) return silence(out, n);
    if (!joined_) {
      if (w - start < p.target) return hold(out, n, Result::Priming);   // a new stream: not enough yet
      join(w, p.target);
    }
    if (w < pos_) return discard(out, n);   // never within one stream; a defence
    int64_t avail = int64_t(w - pos_);
    Result result = Result::Played;
    if (priming_) {
      if (avail < int64_t(p.target)) return hold(out, n, Result::Priming);
      priming_ = false;
      smoothed_ = double(avail);
    }
    if (avail > int64_t(2 * p.target) || avail > int64_t(ring.frames())) {   // w - start >= avail > target: joinable
      counters.overruns.fetch_add(1, std::memory_order_relaxed);
      join(w, p.target);
      avail = int64_t(p.target);
      result = Result::Resync;
    }
    fill_.store(float(avail), std::memory_order_relaxed);
    if (avail < int64_t(n)) {   // ran dry: what there is, then the last value; primed to the target from here
      const uint32_t have = uint32_t(avail);
      const Copy c = copy(ring, gen, channel, pos_, have, out);
      if (c != Copy::Good) return c == Copy::Lapped ? lapped(out, n) : discard(out, n);
      pos_ += have;
      if (have > 0) {
        remember(float(out[have - 1]));
        held_ = 0;
      }
      counters.underruns.fetch_add(1, std::memory_order_relaxed);
      priming_ = true;
      if (held_ + (n - have) > stallBound_) return stalled(out, n);
      held_ += n - have;
      std::fill(out + have, out + n, T(last_));
      return Result::Underrun;
    }
    smoothed_ += p.alpha * (double(avail) - smoothed_);
    uint32_t take = n;          // frames consumed
    bool skip = false, repeat = false;
    if (smoothed_ > double(p.target + p.band) && avail >= int64_t(n) + 1) {
      take = n + 1;             // the frame after the block is dropped
      skip = true;
    } else if (smoothed_ < double(p.target) - double(p.band) && n >= 2) {
      take = n - 1;             // the block's last frame repeats the one before it
      repeat = true;
    }
    const uint32_t copied = std::min(take, n);
    const Copy c = copy(ring, gen, channel, pos_, copied, out);
    if (c != Copy::Good) return c == Copy::Lapped ? lapped(out, n) : discard(out, n);
    if (copied < n) out[n - 1] = out[n - 2];
    if (skip) { smoothed_ -= 1.0; counters.skips.fetch_add(1, std::memory_order_relaxed); }
    if (repeat) { smoothed_ += 1.0; counters.repeats.fetch_add(1, std::memory_order_relaxed); }
    pos_ += take;
    remember(float(out[n - 1]));
    held_ = 0;
    stalled_ = false;
    return result;
  }

  // The same without the view (tests; the plug-in admits its blocks through the view, input_effect_core.h directBlock).
  template <class Ring, class T>
  Result read(const Ring& ring, uint32_t channel, uint32_t n, uint32_t hostBlock, T* out) noexcept RB_NONBLOCKING {
    StreamView v;
    return read(ring, channel, n, hostBlock, out, v);
  }

  // Render: the next read starts again at the target (a new source, a host-audio or refused block, an offline one).
  void rejoin() noexcept RB_NONBLOCKING { joined_ = false; }
  // Render: n frames of the last value played, touching no ring (a block whose source snapshot could not be read).
  template <class T>
  void holdLast(T* out, uint32_t n) const noexcept RB_NONBLOCKING {
    std::fill(out, out + n, T(last_));
  }

  // Render: whether this stream has played a sample yet (a Priming block without one is no signal: the plug-in plays
  // literal 0 V, not the trim's offset).
  bool hasLast() const noexcept RB_NONBLOCKING { return haveLast_; }

  // Main (the editor) and tests.
  uint32_t target() const noexcept { return target_.load(std::memory_order_relaxed); }
  float fill() const noexcept { return fill_.load(std::memory_order_relaxed); }   // the last block's raw fill
  uint64_t position() const noexcept { return pos_; }                              // render-owned: tests only
  DriftCounters counters;

private:
  enum class Copy : uint8_t { Good, Lapped, Reopened };
  void remember(float v) noexcept RB_NONBLOCKING { last_ = v; haveLast_ = true; }
  void forget() noexcept RB_NONBLOCKING {   // a new stream or ring: nothing of the old one, its stall included
    last_ = 0.f;
    haveLast_ = false;
    held_ = 0;
    stalled_ = false;
  }
  void join(uint64_t w, uint32_t target) noexcept RB_NONBLOCKING {
    if (stalled_ && w < pos_ + target) {   // a rejoin while this stream has delivered nothing new: never step back
      joined_ = true;                      // onto frames already played; prime from here
      priming_ = true;
      return;
    }
    pos_ = w - target;
    smoothed_ = double(target);
    priming_ = false;
    joined_ = true;
    counters.joins.fetch_add(1, std::memory_order_relaxed);
  }
  // The last value for `n` more frames, unless that holds it past the bound: then silence (Stalled), counted once.
  template <class T>
  Result hold(T* out, uint32_t n, Result r) noexcept RB_NONBLOCKING {
    if (held_ + n > stallBound_) return stalled(out, n);
    held_ += n;
    holdLast(out, n);
    return r;
  }
  template <class T>
  Result stalled(T* out, uint32_t n) noexcept RB_NONBLOCKING {
    if (!stalled_) counters.stalls.fetch_add(1, std::memory_order_relaxed);
    stalled_ = true;
    std::fill(out, out + n, T(0));
    return Result::Stalled;
  }
  template <class T>
  Result silence(T* out, uint32_t n) noexcept RB_NONBLOCKING {
    std::fill(out, out + n, T(0));
    return Result::Discarded;
  }
  template <class T>
  Result discard(T* out, uint32_t n) noexcept RB_NONBLOCKING {   // a reopen raced the block: no view either
    counters.reopened.fetch_add(1, std::memory_order_relaxed);
    joined_ = false;
    forget();
    return silence(out, n);
  }
  // Copies `k` frames from `from`; Lapped when the writer overwrote any of them meanwhile, Reopened when an open()
  // ran since the block took `gen`.
  template <class Ring, class T>
  Copy copy(const Ring& ring, uint32_t gen, uint32_t channel, uint64_t from, uint32_t k, T* out) const noexcept RB_NONBLOCKING {
    for (uint32_t i = 0; i < k; ++i) out[i] = T(ring.at(from + i, channel));
    if (!ring.stable(gen)) return Copy::Reopened;
    return k == 0 || ring.writing() <= from + ring.frames() ? Copy::Good : Copy::Lapped;
  }
  template <class T>
  Result lapped(T* out, uint32_t n) noexcept RB_NONBLOCKING {
    counters.laps.fetch_add(1, std::memory_order_relaxed);
    joined_ = false;                       // the next block joins at the target (with the fill checked again)
    return hold(out, n, Result::Resync);   // what was copied may be torn: this block holds
  }

  bool joined_{false}, priming_{false}, haveLast_{false}, stalled_{false};
  uint64_t held_{0};         // frames held (the last value repeated) since the last frame played
  uint64_t stallBound_{0};   // the hold bound in frames, for the stream of the current read
  uint64_t incarnation_{0};   // the ring this reader follows (CaptureRing::incarnation(), never an address)
  uint32_t generation_{0};
  uint32_t channel_{0};       // the channel it follows (part of its identity with the ring and the stream)
  uint64_t pos_{0};
  double smoothed_{0.0};
  float last_{0.f};
  std::atomic<uint32_t> target_{0};
  std::atomic<float> fill_{0.f};
};

}  // namespace rackbridge::bridge
