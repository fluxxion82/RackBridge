import XCTest
@testable import RackBridgeUICore

/// Owner's review (0.2.1): the "custom" mark names what is custom ("custom: timing trim, buffer"), from the same function
/// that decides ordinary or custom, and takes the user to it: in Advanced, or (phase D) an interface's trim and buffer in
/// Audio and timing.
final class CustomMarkTests: XCTestCase {
  func snapshot() throws -> Snapshot {
    let url = try XCTUnwrap(Bundle.module.url(forResource: "snapshot-studio-a", withExtension: "json", subdirectory: "Fixtures"))
    var s = try Snapshot.decode(Data(contentsOf: url))
    s.config.deviceTrimMs = [:]
    s.config.deviceBufferFrames = [:]
    return s
  }

  func page(_ s: Snapshot) -> HardwarePage {
    var p = HardwarePage()
    _ = p.follow(s, busy: false)
    return p
  }

  func testTheInterfaceMarkNamesItsFields() throws {
    var s = try snapshot()
    XCTAssertEqual(page(s).custom(s).deviceFields("dev1"), [])
    s.config.deviceTrimMs = ["dev1": -0.45]
    XCTAssertEqual(page(s).custom(s).deviceFields("dev1"), ["timing trim"])
    XCTAssertEqual(HardwarePage.Custom.label(["timing trim"]), "custom: timing trim")
    s.config.deviceBufferFrames = ["dev1": 128]
    let both = page(s).custom(s).deviceFields("dev1")
    XCTAssertEqual(both, ["timing trim", "buffer"])
    XCTAssertEqual(HardwarePage.Custom.label(both), "custom: timing trim, buffer")
    XCTAssertEqual(HardwarePage.Custom.audioAccessibility(both), "Show timing trim, buffer in Audio and timing")
    XCTAssertEqual(HardwarePage.Custom.accessibility(["channels"]), "Show channels in Advanced")
    s.config.deviceTrimMs = [:]
    XCTAssertEqual(HardwarePage.Custom.label(page(s).custom(s).deviceFields("dev1")), "custom: buffer")
  }

  func testTheModuleMarkNamesItsFields() throws {
    let s = try snapshot()
    var p = page(s)
    XCTAssertEqual(p.custom(s).moduleFields("es3"), [])
    p.edit { $0.setFirstChannel("es3", inputs: false, first: 17) }
    XCTAssertEqual(HardwarePage.Custom.label(p.custom(s).moduleFields("es3")), "custom: channels")
    p.edit { $0.setPair("es5", 2) }
    XCTAssertEqual(HardwarePage.Custom.label(p.custom(s).moduleFields("es5")), "custom: pair")
    XCTAssertEqual(HardwarePage.Custom.label(["channels", "pair"]), "custom: channels, pair")
    p.edit { $0.liveDevice.channel = 3 }
    XCTAssertEqual(p.custom(s).liveFields, ["Live's output channel"])
    XCTAssertEqual(HardwarePage.Custom.label(p.custom(s).liveFields), "custom: Live's output channel")
  }

  /// The mark opens Advanced and asks the page to bring that field into view (the view scrolls, then clears it).
  func testTheMarkOpensAdvancedAtItsField() throws {
    var p = page(try snapshot())
    XCTAssertFalse(p.advancedOpen)
    p.showInAdvanced(HardwarePage.AdvancedTarget.module("es3"))
    XCTAssertTrue(p.advancedOpen)
    XCTAssertEqual(p.scrollTarget, "advanced.module.es3")
    XCTAssertEqual(HardwarePage.AdvancedTarget.module("es3"), "advanced.module.es3")
    XCTAssertEqual(HardwarePage.AdvancedTarget.live, "advanced.live")
  }

  /// Review in Live: the mark's request is consumed once (it scrolls once, even with Advanced already open), and the row
  /// it names is highlighted until the flash ends.
  func testTheRequestIsConsumedOnceAndHighlightsItsRow() throws {
    var p = page(try snapshot())
    p.advancedOpen = true   // already open: the request is still made
    p.showInAdvanced(HardwarePage.AdvancedTarget.live)
    let first = try XCTUnwrap(p.takeScrollTarget())
    XCTAssertEqual(first.id, "advanced.live")
    XCTAssertNil(p.takeScrollTarget(), "consumed once")
    XCTAssertEqual(p.highlighted, "advanced.live")
    p.endHighlight(first.token + 99)
    XCTAssertEqual(p.highlighted, "advanced.live", "another activation's end leaves it")
    p.endHighlight(first.token)
    XCTAssertNil(p.highlighted)
  }

  /// Advanced's rows, each a row of the page's form with the id a mark scrolls to: Live's channel, the module channels,
  /// then the removals (phase D: the interfaces' trims and buffers are on Audio and timing).
  func testAdvancedRowsCarryTheMarksTargets() throws {
    let p = page(try snapshot())
    let rows = HardwarePage.advancedRows(p.draft)
    XCTAssertEqual(rows.map(\.id), ["advanced.live", "advanced.channels",
                                    "advanced.module.es8", "advanced.module.es3", "advanced.module.es5",
                                    "advanced.remove.dev1", "advanced.remove.dev2"],
                   "review in Live: no stray \"Remove\" heading; the buttons say it")
    // Every row is one of these kinds, each drawn leading-aligned by AdvancedRowView (its frame fills the row).
    XCTAssertFalse(rows.contains { if case .channelsHeading = $0 { return false }; return $0.id.hasSuffix("Heading") })
    XCTAssertFalse(rows.map(\.id).contains { $0.hasPrefix("advanced.device.") }, "no trim or buffer row left in Advanced")
  }

  /// Review: a second press on the same row before the first flash ends: the first timer must not clear the second.
  func testAnEarlierFlashDoesNotEndALaterOne() throws {
    var p = page(try snapshot())
    p.showInAdvanced(HardwarePage.AdvancedTarget.module("es3"))
    let first = try XCTUnwrap(p.takeScrollTarget())
    p.showInAdvanced(HardwarePage.AdvancedTarget.module("es3"))
    let second = try XCTUnwrap(p.takeScrollTarget())
    XCTAssertNotEqual(first.token, second.token)
    p.endHighlight(first.token)
    XCTAssertEqual(p.highlighted, "advanced.module.es3", "the later flash stays")
    p.endHighlight(second.token)
    XCTAssertNil(p.highlighted)
  }
}
