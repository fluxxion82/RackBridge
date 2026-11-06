import Foundation

/// M6 (review A1): a knob's mapping between its value and its travel, with Live's conventions: a vertical drag of
/// `travel` points sweeps the whole range (Shift: ten times finer), ↑ / ↓ and the scroll wheel step a hundredth of the
/// travel (Shift on the keys: ten steps), Option-click returns to `defaultValue`. Times and rates turn on a log taper,
/// the rest linearly; a bipolar knob (curve, a route's depth and offset) has a detent at its centre for a drag (keys and
/// the wheel step through it).
enum KnobTaper: Equatable {
  /// `bipolarFine` (round 3, a route's pitch depth): cubic about the centre, so small values (a vibrato) take a usable
  /// share of the travel; the detent as `bipolar`.
  case linear, log, bipolar, bipolarFine
}

struct KnobScale: Equatable {
  let lower: Double
  let upper: Double
  let defaultValue: Double
  let taper: KnobTaper
  /// A linear or bipolar knob's smallest change (0: continuous); a log knob keeps three significant digits.
  let resolution: Double
  /// What a typed value may reach (round 3: a route's depth past its ring, up to the amount's clamp); the range by default.
  let typedLower: Double
  let typedUpper: Double

  /// Points of vertical drag for the whole range.
  static let travel = 200.0
  /// Bipolar: within this much of the travel from the centre a drag reads the centre.
  static let detent = 0.02

  init(_ range: ClosedRange<Double>, default d: Double, taper: KnobTaper = .linear, resolution: Double = 0,
       typed: ClosedRange<Double>? = nil) {
    lower = range.lowerBound
    upper = range.upperBound
    self.taper = taper
    self.resolution = resolution
    defaultValue = min(max(d, range.lowerBound), range.upperBound)
    typedLower = min(typed?.lowerBound ?? lower, lower)
    typedUpper = max(typed?.upperBound ?? upper, upper)
  }

  /// Drawn from the top (a bipolar or fine bipolar knob).
  var isBipolar: Bool { taper == .bipolar || taper == .bipolarFine }

  /// Envelope attack, decay and release: 0.5 ms … 30 s, log (modulators.h kEnvMinMs, kEnvMaxMs).
  static func envTime(default d: Double) -> KnobScale { KnobScale(0.5...30_000, default: d, taper: .log) }
  /// LFO free rate: 0.01 … 100 Hz, log.
  static func lfoRate(default d: Double = 1) -> KnobScale { KnobScale(0.01...100, default: d, taper: .log) }
  static func phase(default d: Double = 0) -> KnobScale { KnobScale(0...360, default: d, resolution: 1) }
  static func width(default d: Double = 50) -> KnobScale { KnobScale(5...95, default: d, resolution: 1) }
  static func sustain(default d: Double = 70) -> KnobScale { KnobScale(0...100, default: d, resolution: 1) }
  static let curve = KnobScale(-1...1, default: 0, taper: .bipolar, resolution: 0.01)
  /// A bipolar knob over ±`limit` (a route's depth or offset in its destination's unit), detent at 0; `typedLimit`: what
  /// the type-in reaches (the ring's limit when nil); `taper` `.bipolarFine` for a pitch depth.
  static func bipolar(limit: Double, resolution: Double, default d: Double = 0, typedLimit: Double? = nil,
                      taper: KnobTaper = .bipolar) -> KnobScale {
    KnobScale(-limit...limit, default: d, taper: taper, resolution: resolution,
              typed: typedLimit.map { -$0...$0 })
  }

  func clamped(_ v: Double) -> Double { v.isFinite ? min(max(v, lower), upper) : defaultValue }

  /// The value as it is sent and shown: clamped, three significant digits (log) or on the resolution (linear, bipolar).
  func rounded(_ v: Double) -> Double { onResolution(clamped(v), clamp: clamped) }

  /// A typed value: clamped to what the type-in reaches (`typedLower`…`typedUpper`), on the resolution.
  func typed(_ v: Double) -> Double {
    let clamp = { (x: Double) in x.isFinite ? min(max(x, typedLower), typedUpper) : defaultValue }
    return onResolution(clamp(v), clamp: clamp)
  }

  private func onResolution(_ c: Double, clamp: (Double) -> Double) -> Double {
    switch taper {
    case .log: return clamp(NumericFormat.significant(c))
    case .linear, .bipolar, .bipolarFine:
      guard resolution > 0 else { return c }
      // On multiples of the resolution from 0; a fractional one by its inverse, so 0.1 comes out as 0.1.
      let k = (1 / resolution).rounded()
      return clamp(resolution < 1 ? (c * k).rounded() / k : (c / resolution).rounded() * resolution)
    }
  }

  /// 0…1 along the travel.
  func position(_ v: Double) -> Double {
    let c = clamped(v)
    guard upper > lower else { return 0 }
    switch taper {
    case .log: return log(c / lower) / log(upper / lower)
    case .linear, .bipolar: return (c - lower) / (upper - lower)
    case .bipolarFine:
      let half = (upper - lower) / 2, centre = (lower + upper) / 2
      return 0.5 + 0.5 * cbrt((c - centre) / half)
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
    case .bipolarFine:
      let centre = (lower + upper) / 2, u = 2 * x - 1
      return detent && abs(x - 0.5) <= KnobScale.detent ? centre : centre + (upper - lower) / 2 * u * u * u
    }
  }

  /// A drag from the value it started at, `dy` points upwards (negative: down), rounded.
  func dragged(from start: Double, dy: Double, fine: Bool) -> Double {
    let scale = fine ? 0.1 : 1
    let from = typed(start)
    if from > upper || from < lower {
      // Round 5 (fable round 2 #4): from past the ring (a typed or saved depth), the ring's span per travel from the value
      // itself, then on the ring's taper once the drag has come inside it: never a jump to the ring's end.
      let perPoint = (upper - lower) / KnobScale.travel * scale
      let linear = from + dy * perPoint
      let edge = from > upper ? upper : lower
      if (from > upper && linear >= upper) || (from < lower && linear <= lower) { return typed(linear) }
      let rest = dy - (edge - from) / perPoint
      return rounded(value(atPosition: position(edge) + rest / KnobScale.travel * scale))
    }
    return rounded(value(atPosition: position(start) + dy / KnobScale.travel * scale))
  }

  /// `n` hundredths of the travel (an arrow key, an accessibility step; Shift on a key is ten), rounded. A step always
  /// moves a value that is not at the end of its range, even where rounding would hold it, and steps through a bipolar
  /// knob's centre (no detent: successive steps never fall back to it, Codex plan round 1 #10).
  func stepped(_ v: Double, by n: Int) -> Double {
    if let o = beyondRing(typed(v), by: Double(n) / 100) { return o }
    let from = rounded(v)
    var to = rounded(value(atPosition: position(from) + Double(n) / 100, detent: false))
    if to == from, n != 0, taper != .log, resolution > 0 { to = rounded(from + Double(n.signum()) * resolution) }
    return to
  }

  /// `lines` scroll-wheel lines upwards (a trackpad's points / 10), a hundredth of the travel each (Shift: a thousandth),
  /// through a bipolar knob's centre (no detent).
  func scrolled(_ v: Double, lines: Double, fine: Bool) -> Double {
    if let o = beyondRing(typed(v), by: lines / 100 * (fine ? 0.1 : 1)) { return o }
    return rounded(value(atPosition: position(v) + lines / 100 * (fine ? 0.1 : 1), detent: false))
  }

  /// A value past the ring (a typed or saved one: a route's depth up to the amount's clamp) steps from itself, in its own
  /// direction, by `fraction` of the ring's span, within what the type-in reaches; nil inside the ring (Codex plan round
  /// 3 #3: ↑ on a 60 st depth must not jump to the ring's 24 st).
  private func beyondRing(_ from: Double, by fraction: Double) -> Double? {
    guard from > upper || from < lower else { return nil }
    return typed(from + fraction * (upper - lower))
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
    let from = scale.typed(v)   // a value past the ring stays itself (Codex plan round 3 #3)
    let to = scale.scrolled(from, lines: total, fine: fine)
    guard to == from else {
      carry = 0
      return to
    }
    // The travel is dropped only at an end it cannot pass: the ring's, or, for a value past the ring, the type-in's limit
    // (Codex plan round 4 #1: small outward deltas past the ring add up).
    let outside = from > scale.upper || from < scale.lower
    let top = outside ? scale.typedUpper : scale.upper
    let bottom = outside ? scale.typedLower : scale.lower
    carry = (from >= top && total > 0) || (from <= bottom && total < 0) ? 0 : total
    return nil
  }

  mutating func reset() { carry = 0 }
}

/// M6 fix A (Codex gate 1 #2): one drag of a knob. A modifier pressed or released mid-drag (Shift or ⌘: fine) changes
/// the speed from where the drag is: each change starts a new stretch from the value reached, so the value never
/// jumps (applying the new speed to the whole translation would). `dy` is the drag's translation upwards since
/// mouse-down.
struct KnobDrag: Equatable {
  /// The value the current stretch started from.
  private(set) var start: Double
  /// The value the drag has reached (what the view holds and sends).
  private(set) var value: Double
  /// The translation the current stretch started at, and the last one seen.
  private var origin = 0.0
  private var lastDy = 0.0
  private var fine: Bool?

  init(from v: Double) {
    start = v
    value = v
  }

  mutating func moved(dy: Double, fine f: Bool, scale: KnobScale) -> Double {
    if let was = fine, was != f {
      start = value
      origin = lastDy
    }
    fine = f
    lastDy = dy
    value = scale.dragged(from: start, dy: dy - origin, fine: f)
    return value
  }

  /// Fix D (Codex gate 4 #1): the knob's unit changed under the drag (a route's destination, mode or source): it goes on
  /// from `v`, the value in the new unit, from where the hand is now.
  mutating func rebase(_ v: Double) {
    start = v
    value = v
    origin = lastDy
  }
}

/// M6 fix A (review 1-5 #3, #8): which scroll-wheel events over a knob turn it. The knob's monitor lives while the
/// pointer is over the knob, and AppKit also reports hovering when the page scrolls a knob under a still pointer, so:
/// a trackpad (or Magic Mouse) gesture is the knob's only if it began (or may begin) over the knob; one that began
/// elsewhere, and its coasting, pass to the page. The coasting of a gesture the knob took is swallowed: it neither
/// turns the knob nor scrolls the page. A mouse wheel (no phases) is the knob's once the pointer has moved since the
/// page last took a notch, or the wheel has rested `settle` since; until then the page keeps scrolling. A knob that is
/// not hovered by the pointer's own move (`init()`) takes the first notch.
struct KnobWheel {
  enum Phase: Equatable { case none, mayBegin, began, changed, ended }
  enum Verdict: Equatable { case turn, swallow, pass }

  struct Event {
    var phase: Phase = .none
    /// A coasting event after the fingers lifted.
    var momentum = false
    /// The pointer, in screen points.
    var location: CGPoint
    /// Seconds (an event's timestamp).
    var time: TimeInterval
  }

  /// How long a mouse wheel rests after a notch the page took before a still pointer's knob takes the wheel.
  static let settle: TimeInterval = 0.3
  /// How far the pointer moves (points) before it counts as moved.
  static let moved: CGFloat = 1

  /// A phased gesture: it began over the knob (true) or elsewhere (false, nil).
  private var gesture: Bool?
  private var armed = false
  /// The last notch the page kept: where the pointer was, and when.
  private var passed: (location: CGPoint, time: TimeInterval)?

  init() {}

  /// Hovering began with the pointer at `location` at `time`: it may have moved there, or the page may have scrolled the
  /// knob under it; as if the page had just taken a notch there.
  init(hoverAt location: CGPoint, time: TimeInterval) {
    passed = (location, time)
  }

  mutating func take(_ e: Event) -> Verdict {
    if e.momentum { return gesture == true ? .swallow : .pass }
    switch e.phase {
    case .mayBegin:
      gesture = true
      return .swallow
    case .began:
      gesture = true
      return .turn
    case .changed:
      return gesture == true ? .turn : .pass
    case .ended:
      return gesture == true ? .swallow : .pass   // kept for the coasting that follows
    case .none:
      gesture = nil
      if armed { return .turn }
      if let p = passed, e.time - p.time < KnobWheel.settle,
         hypot(e.location.x - p.location.x, e.location.y - p.location.y) <= KnobWheel.moved {
        passed = (p.location, e.time)
        return .pass
      }
      armed = true
      return .turn
    }
  }

  /// An event's travel in wheel lines, upwards as the hand moves (the fingers, or the wheel's top, away from the user),
  /// whether or not natural scrolling inverts it (`inverted`: `NSEvent.isDirectionInvertedFromDevice`). A mouse's Shift
  /// makes its notches horizontal (deltaY 0): they count too; a trackpad's sideways swipe does not. A trackpad's points
  /// are tenths of a line.
  static func lines(deltaX: CGFloat, deltaY: CGFloat, precise: Bool, inverted: Bool) -> Double {
    let raw = deltaY != 0 || precise ? deltaY : deltaX
    let hand = Double(inverted ? -raw : raw)
    return precise ? hand / 10 : hand
  }
}

/// Fix E (review 17-18 #7; amends design §10.2's "each wheel step is one undo step"): the wheel's steps over a knob as one
/// undo step per gesture. A trackpad's phased scroll that began over the knob is one, from its first step to its end (its
/// coasting is ignored anyway); a mouse wheel's notches are one until it rests for `idle`. `take` says when the knob opens
/// the editor's gesture (`EditorCore.beginGesture`) and when it closes it; `idleEnds` closes a mouse wheel's at rest.
struct WheelGrouping: Equatable {
  enum Action: Equatable { case none, begin, end }
  static let idle: TimeInterval = 0.5
  private(set) var open = false
  /// The open group's (or the last one's) number; a queued idle check names the group it was queued for (Codex gate
  /// 5c: a mouse notch's check, still queued after the pointer left and came back, closed a later trackpad gesture's).
  private(set) var group = 0
  /// The open group is a mouse wheel's (it ends at rest), not a phased gesture's (it ends at its end).
  private var mouse = false
  private var lastStep: TimeInterval = 0

  init() {}

  /// One wheel event, as `KnobWheel` judged it, at `now` (seconds, a monotonic clock).
  mutating func take(_ e: KnobWheel.Event, _ verdict: KnobWheel.Verdict, now: TimeInterval) -> Action {
    guard verdict != .pass, !e.momentum else { return .none }
    switch e.phase {
    case .ended:
      guard open else { return .none }
      open = false
      return .end
    case .mayBegin:
      return .none
    case .began, .changed:
      guard verdict == .turn else { return .none }
      mouse = false
      if open { return .none }
      return begin()
    case .none:
      guard verdict == .turn else { return .none }
      lastStep = now
      if open {
        mouse = true
        return .none
      }
      mouse = true
      return begin()
    }
  }

  private mutating func begin() -> Action {
    open = true
    group &+= 1
    return .begin
  }

  /// A mouse wheel's group at `now`, checked by a callback queued for `group`: true (the knob closes it) once no notch
  /// came for `idle`. A phased gesture's group, or a later group than the callback's, stays open.
  mutating func idleEnds(now: TimeInterval, group: Int) -> Bool {
    guard open, mouse, group == self.group, now - lastStep >= WheelGrouping.idle else { return false }
    open = false
    return true
  }

  /// The pointer left, the knob went or was disabled: true when a group was open (the knob closes it).
  mutating func stop() -> Bool {
    defer { open = false }
    return open
  }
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

/// Which modifier keys a knob gesture reads (fix C, Phase A gate #2 and #6): the flags of the mouse event being handled
/// (the drag's, the click's), which carry the keys held when it happened, a real keyboard's or those of a synthetic
/// event; the keyboard's state now (`NSEvent.modifierFlags`, which a synthetic event's flags never reach) only when the
/// event being handled is not a mouse event or there is none. Generic over the flag type (AppKit's
/// `NSEvent.ModifierFlags` in the view).
enum GestureModifiers {
  static func flags<F>(event: F?, eventIsMouse: Bool, global: F) -> F {
    if let event, eventIsMouse { return event }
    return global
  }
}
