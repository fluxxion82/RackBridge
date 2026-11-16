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
    p.typeTrim("dev1", "-0.45", s)
    XCTAssertEqual(p.trimText("dev1", s), "-0.45")
    XCTAssertEqual(p.trimText("dev2", s), "0.00 ms", "another interface's field shows its own value")
    XCTAssertEqual(p.deviceTrim("dev1", s), -0.45, "the prospective trim (confirmation review b), still typed text")
    XCTAssertNotNil(p.trimEntry)
    XCTAssertTrue(p.commitTrim(s))
    XCTAssertEqual(p.deviceTrim("dev1", s), -0.45)
    XCTAssertNil(p.trimEntry)
  }

  func testAnInvalidTextIsDroppedAndEscapeCancels() throws {
    let s = try snapshot()
    var p = page(s)
    p.typeTrim("dev1", "abc", s)
    XCTAssertFalse(p.commitTrim(s), "not a number: nothing set")
    XCTAssertNil(p.trimEntry, "the text is dropped, as Return drops it")
    XCTAssertEqual(p.deviceTrim("dev1", s), -0.1)
    p.typeTrim("dev1", "-0.45", s)
    p.cancelTrim()
    XCTAssertNil(p.trimEntry)
    XCTAssertEqual(p.deviceTrim("dev1", s), -0.1)
  }

  /// The reviewer's sequence: a buffer edit, -0.45 typed without Return, Revert: the text is gone, nothing flushes later.
  func testEveryResetCancelsThePendingText() throws {
    var s = try snapshot()
    var p = page(s)
    p.edit(buffer: "dev1", frames: 64)
    p.typeTrim("dev1", "-0.45", s)
    p.revert(s)
    XCTAssertNil(p.trimEntry, "Revert")
    XCTAssertFalse(p.commitTrim(s), "a later flush finds nothing")
    XCTAssertEqual(p.deviceTrim("dev1", s), -0.1)
    // Another editor's studio taken by a page without an edit (an unchanged typed value is none; a changed one is kept,
    // testATypedTrimAloneIsKeptAcrossAnotherEditorsApply).
    p.typeTrim("dev1", "-0.10", s)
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
    p.typeTrim("dev1", "1", s)
    _ = p.follow(s, busy: false)
    XCTAssertNil(p.trimEntry, "a completed Apply")
    // The recovery draft (only a refused setup has one).
    p.typeTrim("dev1", "1", s)
    s.studio.refused = "modules[1]: unknown type 'esx8md'"
    _ = p.askRecovery(s)
    s.studio.recovery = RecoveryDraft(studio: s.studio.json, outputTrims: [:])
    _ = p.follow(s, busy: false)
    XCTAssertNil(p.trimEntry, "the recovery draft")
  }

  /// Change… replaces the record under the same id: the text typed for the old interface is not carried over, and a
  /// commit for an identity the page no longer has is refused.
  func testAReplacedInterfaceTakesNoTextTypedForTheOldOne() throws {
    let s = try snapshot()
    var p = page(s)
    p.typeTrim("dev1", "-0.45", s)
    p.edit { $0.replaceDevice("dev1", uid: "CL-UID", name: "Clarett 8Pre") }
    XCTAssertNil(p.trimEntry)
    XCTAssertFalse(p.commitTrim(s))
    XCTAssertEqual(p.deviceTrim("dev1", s), 0, "the replaced record starts afresh")
    // An entry whose identity no longer matches is refused even if it survived.
    var q = page(s)
    q.trimEntry = HardwarePage.TrimEntry(device: "dev1", uid: "OLD-UID", name: "ES-8", text: "-0.45", baseline: -0.1)
    XCTAssertFalse(q.commitTrim(s))
    XCTAssertEqual(q.deviceTrim("dev1", s), -0.1)
    // A stepper step on that interface supersedes its text.
    q.typeTrim("dev1", "-0.45", s)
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
    p.typeTrim("dev1", "-0.45", s)
    p.commitBeforeApply(s)
    XCTAssertTrue(p.canApply(s), "a trim does not change the checked studio")
    guard case .setStudio(_, let trims, _, _, _) = p.applyCommand(s) else { return XCTFail("not setStudio") }
    XCTAssertEqual(trims, ["dev1": -0.45])
    p.typeTrim("dev1", "x", s)
    p.commitBeforeApply(s)
    XCTAssertNil(p.trimEntry)
    XCTAssertEqual(p.deviceTrim("dev1", s), -0.45)
  }

  /// Confirmation review (a): a name-only record replaced by another name-only one (both UIDs empty) drops the text:
  /// the same UID-or-name rule that decides `replaced(id)`.
  func testANameOnlyReplacementDropsTheText() throws {
    var s = try snapshot()
    var d = HardwareDraft()
    d.devices = [DraftDevice(id: "dev1", uid: "", name: "Clarett")]
    d.liveDevice = DraftLiveDevice(uid: "MOTU-UID", name: "UltraLite-mk5", channel: 1)
    d.addBase("es8", device: "dev1", link: "adat")
    s.studio.json = d.json()
    s.config.deviceTrimMs = [:]
    var p = page(s)
    p.typeTrim("dev1", "-0.45", s)
    p.edit { $0.moveEs8(link: "usb", uid: "", name: "ES-8") }
    XCTAssertEqual(p.draft.devices[0].uid, "")
    XCTAssertNil(p.trimEntry)
    p.commitBeforeApply(s)
    XCTAssertEqual(p.deviceTrim("dev1", s), 0, "the replacement inherits no pending trim")
  }

  /// Confirmation review (b): a valid typed value for the matching interface is the prospective trim: the page is
  /// changed, a check is due and Apply can follow it; an invalid text or the current value is no change.
  func testAValidTypedValueCountsAsAChange() throws {
    var s = try snapshot()
    var p = page(s)
    p.typeTrim("dev1", "-0.1", s)
    XCTAssertFalse(p.changed(s), "the current value: no change")
    p.typeTrim("dev1", "abc", s)
    XCTAssertFalse(p.changed(s), "not a number: no change")
    p.typeTrim("dev1", "-0.45", s)
    XCTAssertTrue(p.changed(s))
    XCTAssertEqual(p.deviceTrim("dev1", s), -0.45, "shown and judged as the prospective trim")
    XCTAssertEqual(p.state(s), .pending, "its check is due")
    _ = p.nextCheck()
    s.studio.check = StudioCheck(serial: p.serial, error: "")
    XCTAssertTrue(p.canApply(s), "Apply enabled without Return")
    p.commitBeforeApply(s)
    guard case .setStudio(_, let trims, _, _, _) = p.applyCommand(s) else { return XCTFail("not setStudio") }
    XCTAssertEqual(trims, ["dev1": -0.45])
    p.typeTrim("dev1", "80", s)
    XCTAssertEqual(p.deviceTrim("dev1", s), TrimMs.limit, "clamped")
  }

  /// Confirmation review (c): ↑ / ↓ step from the typed value when it parses, from the committed one otherwise.
  func testArrowStepsFromTheTypedValue() throws {
    let s = try snapshot()
    var p = page(s)
    p.typeTrim("dev1", "-0.45", s)
    p.stepTrim("dev1", by: 1, s)
    XCTAssertEqual(p.deviceTrim("dev1", s), -0.44)
    XCTAssertNil(p.trimEntry)
    p.typeTrim("dev1", "x", s)
    p.stepTrim("dev1", by: -1, s)
    XCTAssertEqual(p.deviceTrim("dev1", s), -0.45, "an invalid text: from the committed -0.44")
  }

  /// Confirmation round 3 (1): a typed trim alone is an edit: another editor's Apply does not discard it but offers
  /// "Continue with my changes", which keeps it; Revert drops it.
  func testATypedTrimAloneIsKeptAcrossAnotherEditorsApply() throws {
    var s = try snapshot()
    var p = page(s)
    p.typeTrim("dev1", "-0.45", s)
    var other = HardwareDraft.decode(s.studio.json)
    other.remove("es3")
    s.studio.json = other.json()
    _ = p.follow(s, busy: false)
    XCTAssertNotNil(p.trimEntry, "not discarded")
    XCTAssertEqual(p.state(s), .moved, "Continue with my changes is offered")
    XCTAssertFalse(p.canApply(s))
    _ = p.rebase(s)
    XCTAssertNotNil(p.trimEntry, "kept by Continue with my changes")
    s.studio.check = StudioCheck(serial: p.serial, error: "")
    XCTAssertTrue(p.canApply(s))
    p.commitBeforeApply(s)
    guard case .setStudio(_, let trims, _, _, _) = p.applyCommand(s) else { return XCTFail("not setStudio") }
    XCTAssertEqual(trims?["dev1"], -0.45)
    p.typeTrim("dev1", "-0.3", s)
    p.revert(s)
    XCTAssertNil(p.trimEntry, "Revert drops it")
  }

  /// Confirmation round 3 (2): a zero typed where no trim is set is no change (a missing entry is 0), and committing an
  /// unchanged value leaves nothing behind.
  func testAnUnchangedValueIsNoChange() throws {
    var s = try snapshot()
    s.config.deviceTrimMs = [:]
    var p = page(s)
    p.typeTrim("dev1", "0", s)
    XCTAssertFalse(p.changed(s))
    _ = p.nextCheck()
    s.studio.check = StudioCheck(serial: p.serial, error: "")
    XCTAssertFalse(p.canApply(s), "no needless Apply and restart")
    XCTAssertFalse(p.commitTrim(s), "an unchanged value: nothing set")
    XCTAssertNil(p.trimEntry)
    XCTAssertFalse(p.changed(s))
    p.edit(trim: "dev1", ms: 0)   // a stepper back to zero
    XCTAssertFalse(p.changed(s), "0 against no entry: unchanged")
    // Another editor's studio still replaces a page that holds no edit.
    var q = page(s)
    q.typeTrim("dev1", "0.00", s)
    var other = HardwareDraft.decode(s.studio.json)
    other.remove("es3")
    s.studio.json = other.json()
    _ = q.follow(s, busy: false)
    XCTAssertEqual(q.draft, other)
    XCTAssertNil(q.trimEntry)
  }

  /// Confirmation round 4: an entry is judged against the committed value it was typed over. Another editor changes the
  /// studio and the trim: an unchanged entry follows (and is cleared); a changed one offers Continue with my changes and stays.
  func testAnEntryIsJudgedAgainstTheValueItWasTypedOver() throws {
    let base = try snapshot()   // -0.10 applied
    var incoming = base
    var other = HardwareDraft.decode(base.studio.json)
    other.setLabel("es3", "ES-3 rack")
    incoming.studio.json = other.json()
    incoming.config.deviceTrimMs = ["dev1": -0.2]
    var p = page(base)
    p.typeTrim("dev1", "-0.10", base)
    _ = p.follow(incoming, busy: false)
    XCTAssertEqual(p.draft, other, "an unchanged entry follows")
    XCTAssertNil(p.trimEntry)
    XCTAssertEqual(p.state(incoming), .unchanged)
    var q = page(base)
    q.typeTrim("dev1", "-0.45", base)
    _ = q.follow(incoming, busy: false)
    XCTAssertEqual(q.state(incoming), .moved, "a changed entry offers Continue with my changes")
    XCTAssertEqual(q.trimEntry?.text, "-0.45")
    _ = q.rebase(incoming)
    XCTAssertEqual(q.deviceTrim("dev1", incoming), -0.45, "kept")
    // A trim-only change elsewhere: an unchanged entry is cleared, so the field shows the new value.
    var r = page(base)
    r.typeTrim("dev1", "-0.10", base)
    var trimOnly = base
    trimOnly.config.deviceTrimMs = ["dev1": -0.2]
    _ = r.follow(trimOnly, busy: false)
    XCTAssertNil(r.trimEntry)
    XCTAssertEqual(r.trimText("dev1", trimOnly), "-0.20 ms")
  }
}
