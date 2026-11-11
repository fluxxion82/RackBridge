import XCTest
@testable import RackBridgeUICore

/// M4 fixes: the Output trim rows keep their DMM readings. Task 17b: by port name, with the level they were read at.
final class OutputTrimReadingsTests: XCTestCase {
  private func suite() -> UserDefaults {
    UserDefaults(suiteName: "RackBridgeUICoreTests.OutputTrimReadings.\(UUID().uuidString)")!
  }

  func testOneFieldPerKeyAndEmptyRemoves() {
    let m = OutputTrimReadings(defaults: suite())
    XCTAssertEqual(m.pair(port: "es8.out2"), .init())
    XCTAssertTrue(m.set(port: "es8.out2", .vPlus, "4.94"))
    XCTAssertFalse(m.set(port: "es8.out2", .vPlus, "4.94"), "unchanged")
    XCTAssertTrue(m.set(port: "es8.out2", .vMinus, "−4.98"))
    XCTAssertEqual(m.pair(port: "es8.out2"), .init(vPlus: "4.94", vMinus: "−4.98"))
    XCTAssertEqual(m.defaults.string(forKey: "RackBridge.outputTrim.es8.out2.vPlus"), "4.94", "keyed by port name")
    XCTAssertTrue(m.set(port: "es8.out2", .vPlus, ""))
    XCTAssertNil(m.defaults.object(forKey: OutputTrimReadings.key(port: "es8.out2", .vPlus)), "an empty field removes its key")
    XCTAssertFalse(m.set(port: "", .vPlus, "1"))
    XCTAssertEqual(m.pair(port: "es3.out9"), .init())
    XCTAssertTrue(m.set(port: "es3.out2", .vPlus, "5.01"), "any port")
    XCTAssertEqual(m.pair(port: "es3.out2").vPlus, "5.01")
  }

  /// Task 17b: an older editor's per-index key `out<n>` reads as es8.out<n>'s, until that field is written.
  func testTheOldPerIndexKeyReadsAsEs8Out() {
    let d = suite()
    d.set("4.97", forKey: "RackBridge.outputTrim.out3.vPlus")
    d.set("-5.02", forKey: "RackBridge.outputTrim.out3.vMinus")
    let m = OutputTrimReadings(defaults: d)
    XCTAssertEqual(m.pair(port: "es8.out3"), .init(vPlus: "4.97", vMinus: "-5.02", level: 5), "an older pair reads level 5")
    XCTAssertEqual(m.pair(port: "es3.out3"), .init(), "only es8.out<n>")
    XCTAssertTrue(m.set(port: "es8.out3", .vPlus, ""))
    XCTAssertEqual(m.pair(port: "es8.out3").vPlus, "", "the written field replaces the old key (no fallback after a clear)")
    XCTAssertNil(d.object(forKey: "RackBridge.outputTrim.out3.vPlus"))
    XCTAssertEqual(m.pair(port: "es8.out3").vMinus, "-5.02", "the other field still reads the old key")
  }

  /// Task 17b (Codex item 77): a pair is read at one level: V+ at 4.25 over a level-5 pair clears V− and stores 4.25.
  func testAPairIsReadAtOneLevel() {
    let m = OutputTrimReadings(defaults: suite())
    m.set(port: "generic.out1", .vPlus, "5.02")
    m.set(port: "generic.out1", .vMinus, "-4.98")
    XCTAssertEqual(m.pair(port: "generic.out1").level, 5)
    XCTAssertTrue(m.set(port: "generic.out1", .vPlus, "4.30", level: 4.25))
    XCTAssertEqual(m.pair(port: "generic.out1"), .init(vPlus: "4.30", vMinus: "", level: 4.25))
    XCTAssertTrue(m.set(port: "generic.out1", .vMinus, "-4.20", level: 4.25))
    XCTAssertEqual(m.pair(port: "generic.out1"), .init(vPlus: "4.30", vMinus: "-4.20", level: 4.25), "the same level keeps both")
  }

  func testTwoEditorsInterleavedNeverOverwriteEachOther() {
    // Two editors open at once (two RackBridgeStates in Live's process), each with its own memory on the same defaults.
    let d = suite()
    let a = OutputTrimReadings(defaults: d)
    let b = OutputTrimReadings(defaults: d)
    a.set(port: "es8.out1", .vPlus, "4.94")
    b.set(port: "es8.out2", .vPlus, "4.97")
    a.set(port: "es8.out1", .vMinus, "-4.98")
    b.set(port: "es8.out1", .vPlus, "4.95")      // the same output, the other editor: the later edit wins, the other field stays
    b.set(port: "es8.out2", .vMinus, "-5.01")
    XCTAssertEqual(a.pair(port: "es8.out2"), .init(vPlus: "4.97", vMinus: "-5.01"), "a reads b's edits at once (nothing cached)")
    let reopened = OutputTrimReadings(defaults: d)   // an editor opened afterwards
    XCTAssertEqual(reopened.pair(port: "es8.out1"), .init(vPlus: "4.95", vMinus: "-4.98"))
    XCTAssertEqual(reopened.pair(port: "es8.out2"), .init(vPlus: "4.97", vMinus: "-5.01"))
  }

  func testAnotherEditorsEditIsSeenAtTheNextPushWhateverTheSnapshot() {
    // Two editors (A, B) on one defaults store; B's pushes carry identical snapshots (a stopped bridge), so only the
    // readings can make B publish.
    let d = suite()
    let a = OutputTrimReadings(defaults: d)
    let b = OutputTrimReadings(defaults: d)
    let ports = (1...8).map { "es8.out\($0)" }
    var bView = TrimReadingsView()
    XCTAssertFalse(bView.changed(b, ports: ports), "the first push only records")
    XCTAssertFalse(bView.changed(b, ports: ports), "nothing changed: no publish")
    a.set(port: "es8.out6", .vPlus, "4.94")
    XCTAssertTrue(bView.changed(b, ports: ports), "A's edit: B publishes at its next push")
    XCTAssertEqual(b.pair(port: "es8.out6").vPlus, "4.94", "and shows it")
    XCTAssertFalse(bView.changed(b, ports: ports), "once")
    b.set(port: "es8.out6", .vMinus, "-4.98")   // B's own edit (it published at once): seen here at the next push too, harmless
    XCTAssertTrue(bView.changed(b, ports: ports))
    XCTAssertFalse(bView.changed(b, ports: ports))
  }
}
