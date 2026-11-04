import XCTest
@testable import RackBridgeUICore

/// M4 fixes: the Output trim rows keep their DMM readings.
final class OutputTrimReadingsTests: XCTestCase {
  private func suite() -> UserDefaults {
    UserDefaults(suiteName: "RackBridgeUICoreTests.OutputTrimReadings.\(UUID().uuidString)")!
  }

  func testOneFieldPerKeyAndEmptyRemoves() {
    let m = OutputTrimReadings(defaults: suite())
    XCTAssertEqual(m.pair(out: 2), .init())
    XCTAssertTrue(m.set(out: 2, .vPlus, "4.94"))
    XCTAssertFalse(m.set(out: 2, .vPlus, "4.94"), "unchanged")
    XCTAssertTrue(m.set(out: 2, .vMinus, "−4.98"))
    XCTAssertEqual(m.pair(out: 2), .init(vPlus: "4.94", vMinus: "−4.98"))
    XCTAssertTrue(m.set(out: 2, .vPlus, ""))
    XCTAssertNil(m.defaults.object(forKey: OutputTrimReadings.key(out: 2, .vPlus)), "an empty field removes its key")
    XCTAssertFalse(m.set(out: 9, .vPlus, "1"))
    XCTAssertEqual(m.pair(out: 9), .init())
  }

  func testTwoEditorsInterleavedNeverOverwriteEachOther() {
    // Two editors open at once (two RackBridgeStates in Live's process), each with its own memory on the same defaults.
    let d = suite()
    let a = OutputTrimReadings(defaults: d)
    let b = OutputTrimReadings(defaults: d)
    a.set(out: 1, .vPlus, "4.94")
    b.set(out: 2, .vPlus, "4.97")
    a.set(out: 1, .vMinus, "-4.98")
    b.set(out: 1, .vPlus, "4.95")      // the same output, the other editor: the later edit wins, the other field stays
    b.set(out: 2, .vMinus, "-5.01")
    XCTAssertEqual(a.pair(out: 2), .init(vPlus: "4.97", vMinus: "-5.01"), "a reads b's edits at once (nothing cached)")
    let reopened = OutputTrimReadings(defaults: d)   // an editor opened afterwards
    XCTAssertEqual(reopened.pair(out: 1), .init(vPlus: "4.95", vMinus: "-4.98"))
    XCTAssertEqual(reopened.pair(out: 2), .init(vPlus: "4.97", vMinus: "-5.01"))
  }

  func testAnotherEditorsEditIsSeenAtTheNextPushWhateverTheSnapshot() {
    // Two editors (A, B) on one defaults store; B's pushes carry identical snapshots (a stopped bridge), so only the
    // readings can make B publish.
    let d = suite()
    let a = OutputTrimReadings(defaults: d)
    let b = OutputTrimReadings(defaults: d)
    var bView = TrimReadingsView()
    XCTAssertFalse(bView.changed(b), "the first push only records")
    XCTAssertFalse(bView.changed(b), "nothing changed: no publish")
    a.set(out: 6, .vPlus, "4.94")
    XCTAssertTrue(bView.changed(b), "A's edit: B publishes at its next push")
    XCTAssertEqual(b.pair(out: 6).vPlus, "4.94", "and shows it")
    XCTAssertFalse(bView.changed(b), "once")
    b.set(out: 6, .vMinus, "-4.98")   // B's own edit (it published at once): seen here at the next push too, harmless
    XCTAssertTrue(bView.changed(b))
    XCTAssertFalse(bView.changed(b))
  }
}
