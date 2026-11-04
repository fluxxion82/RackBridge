import XCTest
@testable import RackBridgeUICore

final class MiddleTruncationTests: XCTestCase {
  private func chars(_ s: String) -> Double { Double(s.count) }

  func testAShortTitleIsKept() {
    XCTAssertEqual(MiddleTruncation.fit("Linear", maxWidth: 10, width: chars), "Linear")
    XCTAssertEqual(MiddleTruncation.fit("0123456789", maxWidth: 10, width: chars), "0123456789")
  }

  /// C28: the 64-character name keeps its start and its end.
  func testALongTitleIsShortenedInTheMiddle() {
    let name = "Silent Way calibration of the Moog Mother-32 VCO, second run 202"
    let t = MiddleTruncation.fit(name, maxWidth: 25, width: chars)
    XCTAssertEqual(t, "Silent Way c\u{2026}cond run 202")
    XCTAssertEqual(t.count, 25)
  }

  func testNoRoomLeavesTheEllipsis() {
    XCTAssertEqual(MiddleTruncation.fit("abcdef", maxWidth: 1, width: chars), "\u{2026}")
    XCTAssertEqual(MiddleTruncation.fit("abcdef", maxWidth: 0, width: chars), "\u{2026}")
  }
}
