import XCTest
@testable import RackBridgeUICore

/// Review of 0.2.1, finding 1: the timing trim's typed text lives in the page state (`HardwarePage.trimEntry`), for one
/// interface identity (id and UID). Every reset of the page cancels it, a replaced record cancels it, a commit counts
/// only for the identity it was typed for, and Apply commits a pending valid text first (an invalid one is dropped, as
/// Return drops it).
final class TrimEntryTests: XCTestCase {
  func snapshot() throws -> Snapshot {
    let url = try XCTUnwrap(Bundle.module.url(forResource: "snapshot-studio-a", withExtension: "json", subdirectory: "Fixtures"))
    var s = try Snapshot.decode(Data(contentsOf: url))
    s.config.deviceTrimMs = ["dev1": -0.1]
    return s
  }

  func page(_ s: Snapshot) -> HardwarePage {
    var p = HardwarePage()
    _ = p.follow(s, busy: false)
    return p
  }

  func testTheTextShowsTheValueUntilTypedAndCommitsForItsInterface() throws {
    let s = try snapshot()
    var p = page(s)
    XCTAssertEqual(p.trimText("dev1", s), "-0.10 ms")
    p.typeTrim("dev1", "-0.45")
    XCTAssertEqual(p.trimText("dev1", s), "-0.45")
    XCTAssertEqual(p.trimText("dev2", s), "0.00 ms", "another interface's field shows its own value")
    XCTAssertEqual(p.deviceTrim("dev1", s), -0.1, "not applied before Return")
    XCTAssertTrue(p.commitTrim())
    XCTAssertEqual(p.deviceTrim("dev1", s), -0.45)
    XCTAssertNil(p.trimEntry)
  }

  func testAnInvalidTextIsDroppedAndEscapeCancels() throws {
    let s = try snapshot()
    var p = page(s)
    p.typeTrim("dev1", "abc")
    XCTAssertFalse(p.commitTrim(), "not a number: nothing set")
    XCTAssertNil(p.trimEntry, "the text is dropped, as Return drops it")
    XCTAssertEqual(p.deviceTrim("dev1", s), -0.1)
    p.typeTrim("dev1", "-0.45")
    p.cancelTrim()
    XCTAssertNil(p.trimEntry)
    XCTAssertEqual(p.deviceTrim("dev1", s), -0.1)
  }

  /// The reviewer's sequence: a buffer edit, -0.45 typed without Return, Revert: the text is gone, nothing flushes later.
  func testEveryResetCancelsThePendingText() throws {
    var s = try snapshot()
    var p = page(s)
    p.edit(buffer: "dev1", frames: 64)
    p.typeTrim("dev1", "-0.45")
    p.revert(s)
    XCTAssertNil(p.trimEntry, "Revert")
    XCTAssertFalse(p.commitTrim(), "a later flush finds nothing")
    XCTAssertEqual(p.deviceTrim("dev1", s), -0.1)
    // Another editor's studio taken by an untouched page.
    p.typeTrim("dev1", "-0.45")
    var other = HardwareDraft.decode(s.studio.json)
    other.remove("es3")
    s.studio.json = other.json()
    _ = p.follow(s, busy: false)
    XCTAssertNil(p.trimEntry, "another editor's studio")
    // A completed Apply.
    p.edit(buffer: "dev1", frames: 64)
    _ = p.nextCheck()
    s.studio.check = StudioCheck(serial: p.serial, error: "")
    p.applied()
    p.typeTrim("dev1", "1")
    _ = p.follow(s, busy: false)
    XCTAssertNil(p.trimEntry, "a completed Apply")
    // The recovery draft.
    p.typeTrim("dev1", "1")
    _ = p.askRecovery()
    s.studio.recovery = RecoveryDraft(studio: s.studio.json, outputTrims: [:])
    _ = p.follow(s, busy: false)
    XCTAssertNil(p.trimEntry, "the recovery draft")
  }

  /// Change… replaces the record under the same id: the text typed for the old interface is not carried over, and a
  /// commit for an identity the page no longer has is refused.
  func testAReplacedInterfaceTakesNoTextTypedForTheOldOne() throws {
    let s = try snapshot()
    var p = page(s)
    p.typeTrim("dev1", "-0.45")
    p.edit { $0.replaceDevice("dev1", uid: "CL-UID", name: "Clarett 8Pre") }
    XCTAssertNil(p.trimEntry)
    XCTAssertFalse(p.commitTrim())
    XCTAssertEqual(p.deviceTrim("dev1", s), 0, "the replaced record starts afresh")
    // An entry whose identity no longer matches is refused even if it survived.
    var q = page(s)
    q.trimEntry = HardwarePage.TrimEntry(device: "dev1", uid: "OLD-UID", text: "-0.45")
    XCTAssertFalse(q.commitTrim())
    XCTAssertEqual(q.deviceTrim("dev1", s), -0.1)
    // A stepper step on that interface supersedes its text.
    q.typeTrim("dev1", "-0.45")
    q.edit(trim: "dev1", ms: 0.2)
    XCTAssertNil(q.trimEntry)
  }

  /// Apply commits a pending valid text first, so the command carries it; an invalid one is dropped.
  func testApplyCommitsAPendingText() throws {
    var s = try snapshot()
    var p = page(s)
    p.edit(buffer: "dev1", frames: 64)
    _ = p.nextCheck()
    s.studio.check = StudioCheck(serial: p.serial, error: "")
    p.typeTrim("dev1", "-0.45")
    p.commitBeforeApply()
    XCTAssertTrue(p.canApply(s), "a trim does not change the checked studio")
    guard case .setStudio(_, let trims, _, _, _) = p.applyCommand(s) else { return XCTFail("not setStudio") }
    XCTAssertEqual(trims, ["dev1": -0.45])
    p.typeTrim("dev1", "x")
    p.commitBeforeApply()
    XCTAssertNil(p.trimEntry)
    XCTAssertEqual(p.deviceTrim("dev1", s), -0.45)
  }
}
