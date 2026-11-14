import XCTest
@testable import RackBridgeUICore

/// Instance and Rack, phase E: the header's notices within 72 pt (`NoticeList.maxHeight`), 4 pt apart. A caption line is
/// about 14 pt; a row with a small button at least 18 pt.
final class NoticeFitTests: XCTestCase {
  private func fit(_ rows: [(full: Double, least: Double, keeps: Bool)]) -> [Double?] {
    NoticeFit.heights(full: rows.map(\.full), least: rows.map(\.least), keeps: rows.map(\.keeps), maxHeight: 72, spacing: 4)
  }

  func testEveryRowWholeWhenAllFit() {
    XCTAssertEqual(fit([(28, 18, true), (14, 14, false), (14, 14, false)]), [28, 14, 14], "28 + 14 + 14 + 8 = 64")
    XCTAssertEqual(fit([]), [])
  }

  /// A long refused command (four lines) above the offline notice with Show: both stay, the Show row whole first.
  func testARowWithAButtonIsLengthenedFirst() {
    XCTAssertEqual(fit([(56, 14, false), (28, 18, true)]), [40, 28], "28 whole, the command gets the 40 pt left of 68")
  }

  /// Five notices: the button's row kept at one line, the rows above it at one line each, the last one left out.
  func testACutLeavesOutARowWithoutAButtonNeverOneWithIt() {
    XCTAssertEqual(fit([(14, 14, false), (56, 14, false), (28, 18, true), (14, 14, false), (28, 14, false)]),
                   [14, 14, 18, 14, nil])
    XCTAssertEqual(fit([(56, 14, false), (56, 14, false), (56, 14, false), (56, 14, false), (28, 18, true)]),
                   [14, 14, 14, nil, 18], "a button at the bottom keeps its row; the fourth text goes")
  }

  /// More buttons than the height holds (never more than two today: the rack's problem and Live elsewhere or the render
  /// order): the first ones stay.
  func testMoreButtonsThanFit() {
    XCTAssertEqual(fit([(30, 30, true), (30, 30, true), (30, 30, true), (14, 14, false)]), [30, 30, nil, nil])
  }
}
