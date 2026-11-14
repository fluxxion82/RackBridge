import XCTest
@testable import RackBridgeUICore

/// Review: the open info texts are registered per editor (its root view), each under a token of its own (owned by its
/// button's view), so one editor's button never removes another's registration, Escape in one editor closes only its
/// own texts, a late callback after the view went registers nothing, and nothing accumulates.
final class HelpClosersTests: XCTestCase {
  final class Editor {}

  func testTwoEditorsDoNotTouchEachOthersTexts() {
    let closers = HelpClosers()
    let a = Editor(), b = Editor()
    var closedA = 0, closedB = 0
    let tokenA = HelpToken(), tokenB = HelpToken()
    closers.opened(tokenA, owner: a) { closedA += 1 }   // "Audio interface" open in editor A
    closers.opened(tokenB, owner: b) { closedB += 1 }   // the same title in editor B
    closers.retire(tokenB)                               // B's button goes away
    XCTAssertTrue(closers.closeAll(owner: a), "A's text is still registered: Escape in A is A's")
    XCTAssertEqual(closedA, 1)
    XCTAssertEqual(closedB, 0)
    XCTAssertFalse(closers.closeAll(owner: a), "nothing open in A any more: Escape is Live's")
    XCTAssertFalse(closers.closeAll(owner: b))
  }

  func testTwoTextsWithTheSameTitleInOneEditorBothClose() {
    let closers = HelpClosers()
    let a = Editor(), b = Editor()
    var closed = 0, otherClosed = 0
    closers.opened(HelpToken(), owner: a) { closed += 1 }
    closers.opened(HelpToken(), owner: a) { closed += 1 }
    closers.opened(HelpToken(), owner: b) { otherClosed += 1 }
    XCTAssertTrue(closers.closeAll(owner: a))
    XCTAssertEqual(closed, 2, "neither overwrote the other")
    XCTAssertEqual(otherClosed, 0, "another editor's text stays open")
  }

  /// SwiftUI's onDisappear comes before AppKit detaches the subtree: a late callback on the retired token registers
  /// nothing; the same view appearing again revives its own token.
  func testALateRegistrationAfterTheViewWentIsRefused() {
    let closers = HelpClosers()
    let a = Editor()
    let token = HelpToken()
    var closed = 0
    closers.opened(token, owner: a) { closed += 1 }
    closers.retire(token)                               // onDisappear
    XCTAssertTrue(token.retired)
    closers.opened(token, owner: a) { closed += 1 }     // the late probe callback
    XCTAssertEqual(closers.count, 0, "no entry remains")
    XCTAssertFalse(closers.closeAll(owner: a))
    closers.revive(token)                               // the same view appears again (a row scrolled back in)
    closers.opened(token, owner: a) { closed += 1 }
    XCTAssertTrue(closers.closeAll(owner: a))
    XCTAssertEqual(closed, 1)
  }

  /// Nothing accumulates: buttons that appear (some with their text open) and disappear leave no trace in the registry.
  func testNothingAccumulates() {
    let closers = HelpClosers()
    let a = Editor()
    for i in 0..<50 {
      let token = HelpToken()
      if i % 2 == 0 { closers.opened(token, owner: a) {} }
      closers.retire(token)
      closers.opened(token, owner: a) {}   // a late callback
    }
    XCTAssertEqual(closers.count, 0)
  }
}
