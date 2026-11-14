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

  /// The "and N more" line is counted inside the cap: with a row left out the rows keep what is left of the height
  /// after the line and its spacing (72 - 14 - 4 = 54); with every row whole there is no line.
  func testTheHintLineIsCountedInsideTheCap() {
    func plan(_ rows: [(full: Double, least: Double, keeps: Bool)]) -> NoticeFit.Plan {
      NoticeFit.plan(full: rows.map(\.full), least: rows.map(\.least), keeps: rows.map(\.keeps), maxHeight: 72, spacing: 4, hint: 14)
    }
    let whole = plan([(28, 18, true), (14, 14, false)])
    XCTAssertEqual(whole.heights, [28, 14])
    XCTAssertFalse(whole.hintShown)
    let cut = plan([(14, 14, false), (56, 14, false), (28, 18, true), (14, 14, false), (28, 14, false)])
    XCTAssertTrue(cut.hintShown)
    XCTAssertEqual(cut.heights, [14, 14, 18, nil, nil], "the fourth row no longer fits beside the line: 18+14+14+8 + 14 + 4 = 72")
    let used = cut.heights.compactMap { $0 }.reduce(0, +) + 4 * Double(cut.heights.compactMap { $0 }.count - 1) + 4 + 14
    XCTAssertLessThanOrEqual(used, 72)
    let buttons = plan([(56, 14, false), (56, 14, false), (56, 14, false), (56, 14, false), (28, 18, true)])
    XCTAssertEqual(buttons.heights.last!, 18, "a button's row is never the one left out")
  }

  /// The model's count (`leftOut`: a row 16 pt, a row with a button 20, the line 13): none while every row fits at its one-line
  /// height, whatever the width; else the rows the cut leaves out with the line's room taken.
  func testWhichRowsAreLeftOut() {
    func out(_ keeps: [Bool]) -> [Int] { NoticeFit.leftOut(keeps: keeps, maxHeight: 72, spacing: 4) }
    XCTAssertEqual(out([]), [])
    XCTAssertEqual(out([true, false, false]), [], "20 + 16 + 16 + 8 = 60")
    XCTAssertEqual(out([true, false, false, false]), [2, 3], "20 + 3 x 16 + 12 = 80 leaves one out; beside the line (55 pt) two go")
    XCTAssertEqual(out([false, false, false, false, false]), [2, 3, 4], "three rows would need 56 > 55 beside the line")
    XCTAssertEqual(out([false, true, false, false, false]), [2, 3, 4])
    XCTAssertEqual(out([true, true, true, true, true]), [2, 3, 4], "buttons first, in order: 20 + 4 + 20 = 44, a third needs 68 > 55")
  }
}
