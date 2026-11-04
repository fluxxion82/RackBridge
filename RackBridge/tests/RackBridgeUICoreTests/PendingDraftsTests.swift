import XCTest
@testable import RackBridgeUICore

/// Codex review (M4 fixes): a slider's typed, unsubmitted draft must reach the host when the editor closes. VST3
/// `removed()` reaches RackBridge::CloseEditor, which drops the controller's delegate before the views disappear, so
/// the slider's `onDisappear` commit sends into nothing; the plug-in flushes `PendingDrafts` first.
final class PendingDraftsTests: XCTestCase {
  /// The editor's link to the plug-in: sends reach the host until the delegate is dropped.
  private final class Link {
    var connected = true
    var sent: [Double] = []
    func send(_ v: Double) { if connected { sent.append(v) } }
  }

  /// A slider as ParamSlider holds it: a draft, applied (once) by commit, both by the flush and by onDisappear.
  private final class Slider {
    let link: Link
    var draft: String?
    init(link: Link) { self.link = link }
    func commit() {
      guard let d = draft else { return }
      draft = nil
      if let v = Double(d) { link.send(v) }
    }
  }

  func testCloseFlushesAnUnsubmittedDraftBeforeTheDelegateIsDropped() {
    let link = Link()
    let drafts = PendingDrafts()
    let slider = Slider(link: link)
    let token = drafts.register { slider.commit() }   // onAppear
    slider.draft = "3.5"                               // typed, focused, no Return
    // RackBridge::CloseEditor's order: flush, then dropEditorDelegate, then the views' onDisappear.
    drafts.flush()
    link.connected = false
    slider.commit()                                    // onDisappear: nothing left to apply
    drafts.unregister(token)
    XCTAssertEqual(link.sent, [3.5], "applied once, while the delegate was still there")
  }

  func testWithoutTheFlushTheDisappearCommitIsLost() {
    // The order the review found: the delegate is gone when onDisappear commits.
    let link = Link()
    let slider = Slider(link: link)
    slider.draft = "3.5"
    link.connected = false
    slider.commit()
    XCTAssertEqual(link.sent, [])
  }

  func testFlushAppliesEveryRegisteredDraftInOrderAndKeepsThemRegistered() {
    let drafts = PendingDrafts()
    var calls: [String] = []
    _ = drafts.register { calls.append("a") }
    let b = drafts.register { calls.append("b") }
    _ = drafts.register { calls.append("c") }
    drafts.unregister(b)
    XCTAssertEqual(drafts.count, 2)
    drafts.flush()
    XCTAssertEqual(calls, ["a", "c"])
    drafts.flush()   // a reopen's close flushes again: each apply is a no-op without a draft
    XCTAssertEqual(calls, ["a", "c", "a", "c"])
    XCTAssertEqual(drafts.count, 2)
  }

  func testAnApplyMayUnregisterOrRegisterDuringTheFlush() {
    let drafts = PendingDrafts()
    var calls: [String] = []
    var first = 0
    first = drafts.register { calls.append("a"); drafts.unregister(first) }
    _ = drafts.register { calls.append("b"); _ = drafts.register { calls.append("late") } }
    drafts.flush()
    XCTAssertEqual(calls, ["a", "b"], "a draft registered during the flush waits for the next one")
    XCTAssertEqual(drafts.count, 2)
    drafts.unregister(12345)   // unknown token: nothing
    XCTAssertEqual(drafts.count, 2)
  }
}
