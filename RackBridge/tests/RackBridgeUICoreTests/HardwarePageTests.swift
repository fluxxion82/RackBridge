import XCTest
@testable import RackBridgeUICore

/// M7 Task 18 (design §11.1, Decision 40): the Hardware page's draft against the snapshots: checkStudio by serial, Apply
/// only for a checked, valid, changed draft, Revert, the refused studio's recovery draft.
final class HardwarePageTests: XCTestCase {
  func snapshot() throws -> Snapshot {
    let url = try XCTUnwrap(Bundle.module.url(forResource: "snapshot-studio-a", withExtension: "json", subdirectory: "Fixtures"))
    return try Snapshot.decode(Data(contentsOf: url))
  }

  func testTheDraftFollowsTheSnapshotUntilEdited() throws {
    var s = try snapshot()
    var p = HardwarePage()
    XCTAssertFalse(p.follow(s, busy: false), "nothing to check: the studio as it is")
    XCTAssertEqual(p.draft, HardwareDraft.decode(s.studio.json))
    XCTAssertEqual(p.state(s), .unchanged)
    XCTAssertFalse(p.canApply(s))
    // Another editor applied a studio: an untouched page follows it.
    var other = HardwareDraft.decode(s.studio.json)
    other.remove("es3")
    s.studio.json = other.json()
    _ = p.follow(s, busy: false)
    XCTAssertEqual(p.draft, other)
  }

  func testEditsAreCheckedByTheirSerialAndOnlyAValidCheckOfTheLatestDraftApplies() throws {
    var s = try snapshot()
    var p = HardwarePage()
    _ = p.follow(s, busy: false)
    p.edit { $0.remove("es3") }
    XCTAssertEqual(p.state(s), .pending, "no check sent yet")
    XCTAssertEqual(p.nextCheck(), .checkStudio(serial: 1, studio: p.draft.json()))
    XCTAssertEqual(p.state(s), .pending)
    s.studio.check = StudioCheck(serial: 1, error: "ES-5: its data output (ES-8 out 7) is not mapped")
    XCTAssertEqual(p.state(s), .error("ES-5: its data output (ES-8 out 7) is not mapped"))
    XCTAssertFalse(p.canApply(s), "an invalid draft never applies")
    s.studio.check = StudioCheck(serial: 1, error: "")
    XCTAssertEqual(p.state(s), .valid)
    XCTAssertTrue(p.canApply(s))
    // A newer edit: the old answer no longer counts.
    p.edit { $0.liveDevice = DraftLiveDevice() }
    XCTAssertEqual(p.state(s), .pending)
    XCTAssertFalse(p.canApply(s))
    _ = p.nextCheck()
    s.studio.check = StudioCheck(serial: 2, error: "")
    XCTAssertTrue(p.canApply(s))
    // Apply: the draft's studio, no maps the page did not edit, no confirmation when nobody loses a port.
    guard case .setStudio(let studio, let trims, let frames, let outputTrims, let confirm) = p.applyCommand(s) else {
      return XCTFail("not setStudio")
    }
    XCTAssertEqual(studio, p.draft.json())
    XCTAssertFalse(studio.contains("liveDevice"), "Same as <device>")
    XCTAssertNil(trims)
    XCTAssertNil(frames)
    XCTAssertNil(outputTrims)
    XCTAssertEqual(confirm, p.draft.losses(ports: s.studio.ports).isEmpty == false)
  }

  func testTrimAndBufferEditsAreSentOnlyWhenTheyChangeSomething() throws {
    var s = try snapshot()
    var p = HardwarePage()
    _ = p.follow(s, busy: false)
    XCTAssertEqual(p.deviceTrim("dev1", s), -1.25)
    XCTAssertEqual(p.bufferFrames("dev1", s), 128)
    p.edit(trim: "dev1", ms: -0.5)
    p.edit(buffer: "dev1", frames: nil)   // the device's own size
    XCTAssertEqual(p.deviceTrim("dev1", s), -0.5)
    XCTAssertNil(p.bufferFrames("dev1", s))
    _ = p.nextCheck()
    s.studio.check = StudioCheck(serial: 1, error: "")
    guard case .setStudio(_, let trims, let frames, _, _) = p.applyCommand(s) else { return XCTFail("not setStudio") }
    XCTAssertEqual(trims, ["dev1": -0.5])
    XCTAssertEqual(frames, [:])
    XCTAssertNil(HardwarePage.bufferChoices[0], "the device's own size first")
    XCTAssertTrue(HardwarePage.bufferChoices.contains(64))
  }

  func testRevertAndApplyHandBackToTheSnapshot() throws {
    var s = try snapshot()
    var p = HardwarePage()
    _ = p.follow(s, busy: false)
    p.edit { $0.remove("es3") }
    p.revert(s)
    XCTAssertEqual(p.draft, HardwareDraft.decode(s.studio.json))
    XCTAssertEqual(p.state(s), .unchanged)
    // Applied: the answer without an error takes the new studio; one with setStudio's refusal keeps the draft.
    p.edit { $0.remove("es3") }
    _ = p.nextCheck()
    s.studio.check = StudioCheck(serial: 1, error: "")
    p.applied()
    let edited = p.draft
    s.commandError = "setStudio: removes es3: Bass (pitch 1) loses its port"
    _ = p.follow(s, busy: true)
    _ = p.follow(s, busy: false)
    XCTAssertEqual(p.draft, edited, "refused: the draft stays")
    p.applied()
    s.commandError = nil
    s.studio.json = edited.json()
    _ = p.follow(s, busy: false)
    XCTAssertEqual(p.state(s), .unchanged)
  }

  func testTheRefusedStudiosRecoveryOpensAsADraftWithItsTrims() throws {
    var s = try snapshot()
    s.studio.refused = "modules[1]: unknown type 'esx8md'"
    var p = HardwarePage()
    _ = p.follow(s, busy: false)
    XCTAssertEqual(p.askRecovery(), .draftFromMigrated)
    var rec = HardwareDraft()
    rec.devices = [DraftDevice(id: "dev1", uid: "", name: "Clarett")]
    rec.addBase("es8", device: "dev1", link: "adat")
    s.studio.recovery = RecoveryDraft(studio: rec.json(), outputTrims: ["es8.out1": OutputTrim(scale: 1.02, offset: 0)])
    XCTAssertTrue(p.follow(s, busy: false), "a check is due for the recovered draft")
    XCTAssertEqual(p.draft, rec)
    XCTAssertEqual(p.recoveredTrims, ["es8.out1": OutputTrim(scale: 1.02, offset: 0)])
    _ = p.nextCheck()
    s.studio.check = StudioCheck(serial: 1, error: "")
    guard case .setStudio(_, _, _, let outputTrims, _) = p.applyCommand(s) else { return XCTFail("not setStudio") }
    XCTAssertEqual(outputTrims, ["es8.out1": OutputTrim(scale: 1.02, offset: 0)])
    // A page that did not start from the recovery sends none.
    var q = HardwarePage()
    _ = q.follow(try snapshot(), busy: false)
    XCTAssertNil(q.recoveredTrims)
  }

  func testDeviceStatusLines() throws {
    var s = try snapshot()
    s.bridge.sampleRate = 48000
    s.bridge.bufferFrames = 128
    let es8 = DraftDevice(id: "dev1", uid: "ES8-UID", name: "ES-8")
    s.studio.devices = [StudioDeviceStatus(id: "dev1", uid: "ES8-UID", name: "ES-8", status: "running")]
    XCTAssertEqual(HardwarePage.statusLine(es8, s), "running · 48 kHz · 128")
    s.bridge.sampleRate = 44100
    XCTAssertEqual(HardwarePage.statusLine(es8, s), "running · 44.1 kHz · 128")
    s.studio.devices[0].status = "offline"
    s.bridge.error = "'ES-8' is not connected"
    XCTAssertEqual(HardwarePage.statusLine(es8, s), "offline: not connected")
    XCTAssertEqual(HardwarePage.startError(es8, s), "'ES-8' is not connected")
    s.studio.devices[0].status = "error"
    s.studio.devices[0].error = "config: ES-3 needs 44.1 or 48 kHz"
    XCTAssertEqual(HardwarePage.statusLine(es8, s), "config: ES-3 needs 44.1 or 48 kHz")
    s.studio.devices[0].status = "stopped"
    XCTAssertEqual(HardwarePage.statusLine(es8, s), "stopped")
    // A device of the draft the studio does not have yet: as the detected devices find it.
    XCTAssertEqual(HardwarePage.statusLine(DraftDevice(id: "dev2", uid: "", name: "Clarett 8Pre"), s), "connected · not applied yet")
    XCTAssertEqual(HardwarePage.statusLine(DraftDevice(id: "dev2", uid: "", name: "ES-9"), s), "offline: not connected")
  }
}
