import XCTest
@testable import RackBridgeUICore

/// M6 (review A1): the knob's taper, drag, keys, scroll, reset, coalescing and the value it shows while held.
final class KnobTests: XCTestCase {
  func testLogTaperCoversTimesAndRatesEvenly() {
    let t = KnobScale.envTime(default: 10)
    XCTAssertEqual(t.position(0.5), 0, accuracy: 1e-12)
    XCTAssertEqual(t.position(30_000), 1, accuracy: 1e-12)
    XCTAssertEqual(t.value(atPosition: 0.5), (0.5 * 30_000).squareRoot(), accuracy: 1e-9, "the middle is the geometric mean")
    XCTAssertEqual(t.rounded(t.value(atPosition: 0.5)), 122, "three significant digits")
    XCTAssertEqual(t.rounded(40_000), 30_000, "clamped")
    XCTAssertEqual(t.rounded(.nan), 10, "not finite: the default")
    let r = KnobScale.lfoRate()
    XCTAssertEqual(r.position(1), 0.5, accuracy: 1e-12, "1 Hz is the middle of 0.01…100 Hz")
  }

  func testDragSweepsTheRangeInTwoHundredPointsAndShiftIsFine() {
    let s = KnobScale.sustain()
    XCTAssertEqual(s.dragged(from: 0, dy: 200, fine: false), 100)
    XCTAssertEqual(s.dragged(from: 50, dy: 20, fine: false), 60)
    XCTAssertEqual(s.dragged(from: 50, dy: 20, fine: true), 51)
    XCTAssertEqual(s.dragged(from: 50, dy: -400, fine: false), 0, "clamped")
    let t = KnobScale.envTime(default: 10)
    XCTAssertEqual(t.dragged(from: 0.5, dy: 100, fine: false), 122)
  }

  func testBipolarDetentHoldsTheCentre() {
    let c = KnobScale.curve
    XCTAssertEqual(c.dragged(from: -0.1, dy: 12, fine: false), 0, "0.06 of the travel up from -0.1: inside the detent")
    XCTAssertEqual(c.dragged(from: 0, dy: 3, fine: false), 0, "within 2 % of the centre")
    XCTAssertEqual(c.dragged(from: 0, dy: 10, fine: false), 0.1)
    XCTAssertEqual(c.dragged(from: 0, dy: -10, fine: false), -0.1)
    XCTAssertEqual(c.rounded(0.004), 0)
    let depth = KnobScale.bipolar(limit: 24, resolution: 0.01)
    XCTAssertEqual(depth.dragged(from: 0, dy: 50, fine: false), 12)
  }

  func testKeysAndScrollStepAHundredthAndAlwaysMove() {
    let s = KnobScale.sustain()
    XCTAssertEqual(s.stepped(70, by: 1), 71)
    XCTAssertEqual(s.stepped(70, by: -10), 60, "Shift: ten steps")
    XCTAssertEqual(s.stepped(100, by: 1), 100, "at the end")
    let p = KnobScale.phase()
    XCTAssertEqual(p.stepped(0, by: 1), 4, "3.6° rounds to 4")
    let w = KnobScale.width()
    XCTAssertEqual(w.stepped(50, by: 1), 51, "0.9 % rounds to 1: a step always moves")
    let t = KnobScale.envTime(default: 10)
    XCTAssertEqual(t.stepped(100, by: 1), 112, "log: 11.6 % per step")
    XCTAssertEqual(s.scrolled(70, lines: 3, fine: false), 73)
    XCTAssertEqual(s.scrolled(70, lines: -10, fine: true), 69)
  }

  /// Codex plan round 1 #10: keys and the wheel step through a bipolar knob's centre; the detent is the drag's.
  func testKeysAndScrollStepThroughTheBipolarCentre() {
    let c = KnobScale.curve
    var v = 0.0
    var up: [Double] = []
    for _ in 0..<3 { v = c.stepped(v, by: 1); up.append(v) }
    XCTAssertEqual(up, [0.02, 0.04, 0.06], "successive ↑ from the centre never fall back to it")
    v = -0.04
    var through: [Double] = []
    for _ in 0..<4 { v = c.stepped(v, by: 1); through.append(v) }
    XCTAssertEqual(through, [-0.02, 0, 0.02, 0.04], "through the centre, one step at a time")
    XCTAssertEqual(c.stepped(0.02, by: -1), 0)
    XCTAssertEqual(c.scrolled(0, lines: 0.5, fine: false), 0.01, "half a line leaves the centre")
    XCTAssertEqual(c.dragged(from: 0, dy: 3, fine: false), 0, "a drag still holds the centre")
    // A trackpad's small deltas add up until they move the value (a tenth of a line is 0.002: under the resolution).
    var t = ScrollTravel()
    var got: [Double?] = []
    v = 0
    for _ in 0..<6 {
      let n = t.scroll(v, lines: 0.1, fine: false, scale: c)
      if let n { v = n }
      got.append(n)
    }
    XCTAssertEqual(got, [nil, nil, 0.01, nil, nil, 0.02], "every third tenth of a line moves it by its resolution")
    var top = ScrollTravel()
    XCTAssertNil(top.scroll(1, lines: 5, fine: false, scale: c), "at the end")
    XCTAssertEqual(top.carry, 0, "the travel does not pile up past an end")
    let s = KnobScale.sustain()
    var u = ScrollTravel()
    XCTAssertEqual(u.scroll(70, lines: 3, fine: false, scale: s), 73, "a whole step moves at once")
  }

  /// Codex gate 1 #2: Shift (or ⌘) pressed or released during a drag changes the speed from there on; the value
  /// never jumps (each modifier change starts a new stretch of the drag from the value it reached).
  func testFineModeChangedMidDragKeepsTheValue() {
    let s = KnobScale.sustain()
    var d = KnobDrag(from: 50)
    XCTAssertEqual(d.moved(dy: 20, fine: false, scale: s), 60)
    XCTAssertEqual(d.moved(dy: 21, fine: true, scale: s), 60, "Shift pressed: one more point is a tenth of a step")
    XCTAssertEqual(d.moved(dy: 31, fine: true, scale: s), 61, "ten fine points: one step")
    XCTAssertEqual(d.moved(dy: 33, fine: false, scale: s), 62, "Shift released: two points are a step")
    XCTAssertEqual(d.moved(dy: 43, fine: false, scale: s), 67)
    XCTAssertEqual(d.moved(dy: 3, fine: false, scale: s), 47, "back down at the normal speed")
    XCTAssertEqual(d.value, 47)
    var f = KnobDrag(from: 50)
    XCTAssertEqual(f.moved(dy: 10, fine: true, scale: s), 51, "a drag that starts fine")
    XCTAssertEqual(f.moved(dy: 20, fine: false, scale: s), 56)
    let t = KnobScale.envTime(default: 10)
    var g = KnobDrag(from: 100)
    let a = g.moved(dy: 40, fine: false, scale: t)
    XCTAssertEqual(g.moved(dy: 40, fine: true, scale: t), a, "no movement: no change when the modifier goes down")
  }

  /// Fix D (Codex gate 4 #1): the knob's unit changed under a drag (a route's destination or mode): the drag goes on from
  /// the new unit's value from where the hand is, with no jump and nothing of the old unit kept.
  func testADragRebasedOnANewUnitGoesOnFromThere() {
    let s = KnobScale.sustain()
    var d = KnobDrag(from: 50)
    XCTAssertEqual(d.moved(dy: 20, fine: false, scale: s), 60)
    d.rebase(30)
    XCTAssertEqual(d.value, 30)
    XCTAssertEqual(d.moved(dy: 20, fine: false, scale: s), 30, "the hand has not moved since")
    XCTAssertEqual(d.moved(dy: 30, fine: false, scale: s), 35, "ten more points: five steps from the new value")
  }

  /// Review 1-5 #3: a knob takes a trackpad gesture only if it began over the knob, and a mouse wheel only once the
  /// pointer has moved since the page last scrolled or the wheel has rested for `settle`; the page keeps the rest.
  func testWheelTakesOnlyGesturesThatBeganOverTheKnob() {
    let p = CGPoint(x: 100, y: 100)
    func ev(_ phase: KnobWheel.Phase, momentum: Bool = false, at q: CGPoint = p, _ t: TimeInterval) -> KnobWheel.Event {
      KnobWheel.Event(phase: phase, momentum: momentum, location: q, time: t)
    }
    // The page scrolled the knob under a still pointer mid-gesture: the rest of the gesture and its coasting pass on.
    var w = KnobWheel(hoverAt: p, time: 10)
    XCTAssertEqual(w.take(ev(.changed, 10.01)), .pass)
    XCTAssertEqual(w.take(ev(.ended, 10.02)), .pass)
    XCTAssertEqual(w.take(ev(.began, momentum: true, 10.03)), .pass)
    XCTAssertEqual(w.take(ev(.changed, momentum: true, 10.04)), .pass)
    // A gesture that begins over the knob turns it; its coasting is swallowed (neither turns nor scrolls the page).
    XCTAssertEqual(w.take(ev(.mayBegin, 11)), .swallow)
    XCTAssertEqual(w.take(ev(.began, 11.01)), .turn)
    XCTAssertEqual(w.take(ev(.changed, 11.02)), .turn)
    XCTAssertEqual(w.take(ev(.ended, 11.03)), .swallow)
    XCTAssertEqual(w.take(ev(.changed, momentum: true, 11.04)), .swallow)
    // A mouse wheel under a still pointer: the page keeps the notches until the wheel rests.
    var m = KnobWheel(hoverAt: p, time: 20)
    XCTAssertEqual(m.take(ev(.none, 20.1)), .pass)
    XCTAssertEqual(m.take(ev(.none, 20.35)), .pass, "0.25 s after the last notch: still the page's")
    XCTAssertEqual(m.take(ev(.none, 20.7)), .turn, "rested 0.35 s: the knob's")
    XCTAssertEqual(m.take(ev(.none, 20.75)), .turn, "and stays the knob's while hovered")
    // The pointer moved onto the knob (or within it) since the last notch the page took: the knob's at once.
    var n = KnobWheel(hoverAt: CGPoint(x: 90, y: 100), time: 30)
    XCTAssertEqual(n.take(ev(.none, 30.05)), .turn)
    // Not hovered by the pointer's own move (a knob mounted under it): the first notch is the knob's.
    var fresh = KnobWheel()
    XCTAssertEqual(fresh.take(ev(.none, 40)), .turn)
  }

  /// Review 1-5 #8: the wheel follows the hand (fingers or the wheel's top moving away: up), natural scrolling or not;
  /// Shift turns a mouse's notches horizontal, which still turn the knob (finely); a trackpad's points are tenths.
  func testWheelLinesFollowTheHand() {
    XCTAssertEqual(KnobWheel.lines(deltaX: 0, deltaY: 1, precise: false, inverted: false), 1)
    XCTAssertEqual(KnobWheel.lines(deltaX: 0, deltaY: -1, precise: false, inverted: true), 1, "natural scrolling")
    XCTAssertEqual(KnobWheel.lines(deltaX: 1, deltaY: 0, precise: false, inverted: false), 1, "Shift-wheel on a mouse")
    XCTAssertEqual(KnobWheel.lines(deltaX: 20, deltaY: 0, precise: true, inverted: false), 0, "a trackpad's sideways swipe")
    XCTAssertEqual(KnobWheel.lines(deltaX: 0, deltaY: -15, precise: true, inverted: true), 1.5)
  }

  func testCoalescerSendsAtMostThirtyTimesASecondAndAlwaysTheLast() {
    var c = EditCoalescer()
    let t0 = Date(timeIntervalSince1970: 1000)
    XCTAssertEqual(c.change(1, now: t0), 1, "the first change goes at once")
    XCTAssertNil(c.change(2, now: t0.addingTimeInterval(0.01)), "held back")
    XCTAssertEqual(c.pending, 2)
    XCTAssertNil(c.tick(now: t0.addingTimeInterval(0.02)))
    XCTAssertEqual(c.tick(now: t0.addingTimeInterval(0.04)), 2, "a pause sends the held value")
    XCTAssertNil(c.change(2, now: t0.addingTimeInterval(0.1)), "the same value is not sent twice")
    XCTAssertEqual(c.change(3, now: t0.addingTimeInterval(0.1)), 3)
    XCTAssertNil(c.change(4, now: t0.addingTimeInterval(0.11)))
    XCTAssertEqual(c.end(4), 4, "the release sends the last value")
    XCTAssertNil(c.lastSent, "and starts over")
    XCTAssertEqual(c.change(5, now: t0.addingTimeInterval(0.12)), 5)
    XCTAssertNil(c.end(5), "already sent")
  }

  func testHeldValueIgnoresStaleSnapshotsUntilTheyAgreeOrTimeOut() {
    var h = HeldValue()
    let t0 = Date(timeIntervalSince1970: 1000)
    XCTAssertEqual(h.shown(snapshot: 10, now: t0), 10)
    h.hold(50)
    XCTAssertTrue(h.dragging)
    XCTAssertEqual(h.shown(snapshot: 10, now: t0.addingTimeInterval(5)), 50, "dragging: the knob's own value")
    h.release(60, now: t0)
    XCTAssertFalse(h.dragging)
    XCTAssertEqual(h.shown(snapshot: 50, now: t0.addingTimeInterval(0.25)), 60, "a stale snapshot")
    XCTAssertFalse(h.settled(snapshot: 50, now: t0.addingTimeInterval(0.25)))
    XCTAssertEqual(h.shown(snapshot: 60.000001, now: t0.addingTimeInterval(0.5)), 60.000001, "the snapshot agrees at float precision")
    XCTAssertTrue(h.settled(snapshot: 60.000001, now: t0.addingTimeInterval(0.5)))
    XCTAssertEqual(h.shown(snapshot: 55, now: t0.addingTimeInterval(1.0)), 55, "timed out: the plug-in's value wins")
    h.clear()
    XCTAssertNil(h.value)
  }

  func testAGestureReadsItsOwnEventsModifiers() {
    struct Keys: OptionSet { let rawValue: Int; static let shift = Keys(rawValue: 1); static let option = Keys(rawValue: 2) }
    XCTAssertEqual(GestureModifiers.flags(event: Keys.shift, eventIsMouse: true, global: Keys()), Keys.shift,
                   "a synthetic drag with Shift on the event only is fine")
    XCTAssertEqual(GestureModifiers.flags(event: Keys.option, eventIsMouse: true, global: Keys()), Keys.option, "Option-click")
    XCTAssertEqual(GestureModifiers.flags(event: Keys(), eventIsMouse: true, global: Keys.shift), Keys(),
                   "the mouse event's own flags win over the keyboard's state")
    XCTAssertEqual(GestureModifiers.flags(event: Keys(), eventIsMouse: false, global: Keys.shift), Keys.shift,
                   "not the gesture's event (a key, a timer): the keyboard's state")
    XCTAssertEqual(GestureModifiers.flags(event: Keys?.none, eventIsMouse: true, global: Keys.option), Keys.option, "no current event")
  }

  /// Fix E (review 17-18 #7): a trackpad scroll over a knob is one undo step from its start to its end; a mouse wheel's
  /// notches one until it rests half a second; another gesture's events and coasting open nothing.
  func testTheWheelsStepsGroupPerGesture() {
    var g = WheelGrouping()
    func ev(_ p: KnobWheel.Phase, momentum: Bool = false) -> KnobWheel.Event { KnobWheel.Event(phase: p, momentum: momentum, location: .zero, time: 0) }
    XCTAssertEqual(g.take(ev(.mayBegin), .swallow, now: 0), .none)
    XCTAssertEqual(g.take(ev(.began), .turn, now: 0.01), .begin)
    XCTAssertEqual(g.take(ev(.changed), .turn, now: 0.02), .none, "the same gesture")
    XCTAssertEqual(g.take(ev(.changed), .turn, now: 3), .none, "however long it pauses")
    XCTAssertEqual(g.take(ev(.ended), .swallow, now: 3.1), .end)
    XCTAssertEqual(g.take(ev(.changed, momentum: true), .swallow, now: 3.2), .none, "its coasting")
    XCTAssertEqual(g.take(ev(.changed), .pass, now: 4), .none, "a gesture that began elsewhere")
    XCTAssertEqual(g.take(ev(.none), .turn, now: 10), .begin, "a mouse wheel's first notch")
    XCTAssertEqual(g.take(ev(.none), .turn, now: 10.3), .none)
    XCTAssertFalse(g.idleEnds(now: 10.6, group: g.group), "0.3 s since the last notch")
    XCTAssertTrue(g.idleEnds(now: 10.81, group: g.group), "rested half a second")
    XCTAssertFalse(g.idleEnds(now: 11, group: g.group), "closed once")
    XCTAssertEqual(g.take(ev(.none), .pass, now: 12), .none, "a notch the page kept")
    XCTAssertEqual(g.take(ev(.none), .turn, now: 12.1), .begin)
    XCTAssertTrue(g.stop(), "the pointer left: closed")
    XCTAssertFalse(g.stop())
  }

  /// Codex gate 5c: a mouse notch's idle callback still queued when the pointer leaves, returns and starts a trackpad
  /// gesture must not close that gesture's group (it would split one gesture into several undo steps).
  func testAStaleWheelIdleCallbackLeavesALaterTrackpadGestureOpen() {
    var g = WheelGrouping()
    func ev(_ p: KnobWheel.Phase) -> KnobWheel.Event { KnobWheel.Event(phase: p, location: .zero, time: 0) }
    XCTAssertEqual(g.take(ev(.none), .turn, now: 10), .begin, "a mouse notch")
    let notchGroup = g.group
    XCTAssertTrue(g.stop(), "the pointer left")
    XCTAssertEqual(g.take(ev(.mayBegin), .swallow, now: 10.1), .none)
    XCTAssertEqual(g.take(ev(.began), .turn, now: 10.2), .begin, "back, a trackpad gesture")
    XCTAssertEqual(g.take(ev(.changed), .turn, now: 10.3), .none)
    XCTAssertFalse(g.idleEnds(now: 10.52, group: notchGroup), "the notch's queued callback")
    XCTAssertFalse(g.idleEnds(now: 10.52, group: g.group), "nor any idle check: a phased group ends at its end")
    XCTAssertEqual(g.take(ev(.changed), .turn, now: 10.6), .none, "still one gesture")
    XCTAssertEqual(g.take(ev(.ended), .swallow, now: 10.7), .end)
  }
}
