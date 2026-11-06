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
}
