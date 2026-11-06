import Foundation

/// M6 (review A1): a knob's mapping between its value and its travel, with Live's conventions: a vertical drag of
/// `travel` points sweeps the whole range (Shift: ten times finer), ↑ / ↓ and the scroll wheel step a hundredth of the
/// travel (Shift on the keys: ten steps), Option-click returns to `defaultValue`. Times and rates turn on a log taper,
/// the rest linearly; a bipolar knob (curve, a route's depth and offset) has a detent at its centre for a drag (keys and
/// the wheel step through it).
enum KnobTaper: Equatable {
  case linear, log, bipolar
}

struct KnobScale: Equatable {
  let lower: Double
  let upper: Double
  let defaultValue: Double
  let taper: KnobTaper
  /// A linear or bipolar knob's smallest change (0: continuous); a log knob keeps three significant digits.
  let resolution: Double

  /// Points of vertical drag for the whole range.
  static let travel = 200.0
  /// Bipolar: within this much of the travel from the centre a drag reads the centre.
  static let detent = 0.02

  init(_ range: ClosedRange<Double>, default d: Double, taper: KnobTaper = .linear, resolution: Double = 0) {
    lower = range.lowerBound
    upper = range.upperBound
    self.taper = taper
    self.resolution = resolution
    defaultValue = min(max(d, range.lowerBound), range.upperBound)
  }

  /// Envelope attack, decay and release: 0.5 ms … 30 s, log (modulators.h kEnvMinMs, kEnvMaxMs).
  static func envTime(default d: Double) -> KnobScale { KnobScale(0.5...30_000, default: d, taper: .log) }
  /// LFO free rate: 0.01 … 100 Hz, log.
  static func lfoRate(default d: Double = 1) -> KnobScale { KnobScale(0.01...100, default: d, taper: .log) }
  static func phase(default d: Double = 0) -> KnobScale { KnobScale(0...360, default: d, resolution: 1) }
  static func width(default d: Double = 50) -> KnobScale { KnobScale(5...95, default: d, resolution: 1) }
  static func sustain(default d: Double = 70) -> KnobScale { KnobScale(0...100, default: d, resolution: 1) }
  static let curve = KnobScale(-1...1, default: 0, taper: .bipolar, resolution: 0.01)
  /// A bipolar knob over ±`limit` (a route's depth or offset in its destination's unit), detent at 0.
  static func bipolar(limit: Double, resolution: Double, default d: Double = 0) -> KnobScale {
    KnobScale(-limit...limit, default: d, taper: .bipolar, resolution: resolution)
  }

  func clamped(_ v: Double) -> Double { v.isFinite ? min(max(v, lower), upper) : defaultValue }

  /// The value as it is sent and shown: clamped, three significant digits (log) or on the resolution (linear, bipolar).
  func rounded(_ v: Double) -> Double {
    let c = clamped(v)
    switch taper {
    case .log: return clamped(NumericFormat.significant(c))
    case .linear, .bipolar:
      guard resolution > 0 else { return c }
      // On multiples of the resolution from 0; a fractional one by its inverse, so 0.1 comes out as 0.1.
      let k = (1 / resolution).rounded()
      return clamped(resolution < 1 ? (c * k).rounded() / k : (c / resolution).rounded() * resolution)
    }
  }

  /// 0…1 along the travel.
  func position(_ v: Double) -> Double {
    let c = clamped(v)
    guard upper > lower else { return 0 }
    switch taper {
    case .log: return log(c / lower) / log(upper / lower)
    case .linear, .bipolar: return (c - lower) / (upper - lower)
    }
  }

  /// The value at a position (clamped to 0…1); a bipolar knob reads its centre within the detent (`detent`: a drag).
  /// Not rounded.
  func value(atPosition p: Double, detent: Bool = true) -> Double {
    let x = p.isFinite ? min(max(p, 0), 1) : position(defaultValue)
    switch taper {
    case .log: return lower * pow(upper / lower, x)
    case .linear: return lower + x * (upper - lower)
    case .bipolar:
      let centre = (lower + upper) / 2
      return detent && abs(x - 0.5) <= KnobScale.detent ? centre : lower + x * (upper - lower)
    }
  }

  /// A drag from the value it started at, `dy` points upwards (negative: down), rounded.
  func dragged(from start: Double, dy: Double, fine: Bool) -> Double {
    rounded(value(atPosition: position(start) + dy / KnobScale.travel * (fine ? 0.1 : 1)))
  }

  /// `n` hundredths of the travel (an arrow key, an accessibility step; Shift on a key is ten), rounded. A step always
  /// moves a value that is not at the end of its range, even where rounding would hold it, and steps through a bipolar
  /// knob's centre (no detent: successive steps never fall back to it, Codex plan round 1 #10).
  func stepped(_ v: Double, by n: Int) -> Double {
    let from = rounded(v)
    var to = rounded(value(atPosition: position(from) + Double(n) / 100, detent: false))
    if to == from, n != 0, taper != .log, resolution > 0 { to = rounded(from + Double(n.signum()) * resolution) }
    return to
  }

  /// `lines` scroll-wheel lines upwards (a trackpad's points / 10), a hundredth of the travel each (Shift: a thousandth),
  /// through a bipolar knob's centre (no detent).
  func scrolled(_ v: Double, lines: Double, fine: Bool) -> Double {
    rounded(value(atPosition: position(v) + lines / 100 * (fine ? 0.1 : 1), detent: false))
  }
}

/// M6 (Codex plan round 1 #10): the wheel's travel over a knob, carried until it moves the value, so a trackpad's small
/// deltas add up instead of each rounding away (a step under the knob's resolution, or a log knob's three digits). The
/// view keeps one per knob and starts it over when the pointer leaves.
struct ScrollTravel: Equatable {
  private(set) var carry = 0.0

  /// The value `lines` more lines from `v`, or nil while the travel has not moved it (the lines are kept; at an end of
  /// the range they are dropped, so the travel never piles up past it).
  mutating func scroll(_ v: Double, lines: Double, fine: Bool, scale: KnobScale) -> Double? {
    let total = carry + lines
    let from = scale.rounded(v)
    let to = scale.scrolled(from, lines: total, fine: fine)
    guard to == from else {
      carry = 0
      return to
    }
    carry = (from >= scale.upper && total > 0) || (from <= scale.lower && total < 0) ? 0 : total
    return nil
  }

  mutating func reset() { carry = 0 }
}

/// M6: a knob drag's edits at most every `interval` (about 30 Hz), the last one always sent on release (review A1). The
/// view feeds every value the drag reaches; `tick` sends a value held back once the interval has passed (the drag paused).
struct EditCoalescer {
  let interval: TimeInterval
  private(set) var lastSent: Double?
  private var lastTime: Date?
  private(set) var pending: Double?

  init(interval: TimeInterval = 1.0 / 30) { self.interval = interval }

  /// The value to send now, or nil (the same as the last sent, or held back until the interval has passed).
  mutating func change(_ v: Double, now: Date) -> Double? {
    if v == lastSent {
      pending = nil
      return nil
    }
    if let t = lastTime, now.timeIntervalSince(t) < interval {
      pending = v
      return nil
    }
    lastTime = now
    lastSent = v
    pending = nil
    return v
  }

  /// The held-back value once the interval has passed since the last send; nil otherwise.
  mutating func tick(now: Date) -> Double? {
    guard let p = pending, let t = lastTime, now.timeIntervalSince(t) >= interval else { return nil }
    lastTime = now
    lastSent = p
    pending = nil
    return p
  }

  /// The drag ended at `v`: the value to send (nil when it was the last one sent); the coalescer starts over.
  mutating func end(_ v: Double) -> Double? {
    let send = v == lastSent ? nil : v
    self = EditCoalescer(interval: interval)
    return send
  }
}

/// M6: the value a knob or field shows while its user owns it (review A1, the pendingDrafts pattern): its own value while
/// dragged, and after release until a snapshot shows it (compared at the float the plug-in keeps) or `timeout` passes,
/// so a stale 4 Hz snapshot never yanks it back. Without a held value it shows the snapshot's.
struct HeldValue: Equatable {
  private(set) var value: Double?
  private(set) var releasedAt: Date?
  static let timeout: TimeInterval = 1.0

  /// Dragging: the knob's own value, whatever the snapshots say.
  mutating func hold(_ v: Double) {
    value = v
    releasedAt = nil
  }

  /// Let go (or a discrete edit: a key, a scroll, a reset, a typed value) at `v`.
  mutating func release(_ v: Double, now: Date) {
    value = v
    releasedAt = now
  }

  mutating func clear() {
    value = nil
    releasedAt = nil
  }

  var dragging: Bool { value != nil && releasedAt == nil }

  func shown(snapshot: Double, now: Date) -> Double {
    guard let v = value else { return snapshot }
    guard let t = releasedAt else { return v }
    return Float(snapshot) == Float(v) || now.timeIntervalSince(t) >= HeldValue.timeout ? snapshot : v
  }

  /// Released, and the snapshot shows the value or the timeout passed: the view clears it.
  func settled(snapshot: Double, now: Date) -> Bool {
    guard let v = value, let t = releasedAt else { return false }
    return Float(snapshot) == Float(v) || now.timeIntervalSince(t) >= HeldValue.timeout
  }
}
