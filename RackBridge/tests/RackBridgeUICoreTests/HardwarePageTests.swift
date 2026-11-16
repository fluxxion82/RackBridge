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

  /// Gate F #4: config.json could not be written (an unwritable directory): the plug-in applies nothing and refuses
  /// setStudio; the page keeps the draft, still valid, and the same Apply can be sent again.
  func testAnApplyWhoseSaveFailedKeepsTheDraftForARetry() throws {
    var s = try snapshot()
    var p = HardwarePage()
    _ = p.follow(s, busy: false)
    p.edit { $0.remove("es3") }
    _ = p.nextCheck()
    s.studio.check = StudioCheck(serial: 1, error: "")
    let command = p.applyCommand(s)
    p.applied()
    let edited = p.draft
    s.commandError = "setStudio: could not save config.json: nothing changed"
    _ = p.follow(s, busy: true)
    _ = p.follow(s, busy: false)
    XCTAssertEqual(p.draft, edited, "the draft stays")
    XCTAssertEqual(p.state(s), .valid, "its check still holds: the studio did not move")
    XCTAssertTrue(p.canApply(s))
    XCTAssertEqual(p.applyCommand(s), command, "the retry sends the same Apply")
  }

  func testTheRefusedStudiosRecoveryOpensAsADraftWithItsTrims() throws {
    var s = try snapshot()
    s.studio.refused = "modules[1]: unknown type 'esx8md'"
    var p = HardwarePage()
    _ = p.follow(s, busy: false)
    XCTAssertEqual(p.askRecovery(s), .draftFromMigrated)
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

  /// Gate F #7: a refused studio whose JSON the typed draft cannot take (a wrong-typed channel) is shown as written,
  /// with why, never silently as an empty draft; a device record without the optional UID decodes (UID "").
  func testARefusedStudioTheDraftCannotTypeIsShownAsWrittenNotAsAnEmptyDraft() throws {
    var s = try snapshot()
    s.studio.refused = "modules[0].outs[1]: not a channel"
    let raw = #"{"devices":[{"id":"dev1","uid":"ES8-UID","name":"ES-8"}],"modules":[{"id":"es8","type":"es8","label":"ES-8","device":"dev1","link":"usb","outs":[1,"two",3,4,5,6,7,8],"ins":[1,2,3,4]}]}"#
    s.studio.json = raw
    var p = HardwarePage()
    _ = p.follow(s, busy: false)
    XCTAssertEqual(p.unreadable?.text, raw, "the studio as written")
    XCTAssertEqual(p.unreadable?.why, "modules[0].outs[1]: Expected to decode Int but found a string instead.")
    XCTAssertEqual(p.state(s), .unchanged, "nothing to apply from it")
    XCTAssertFalse(p.canApply(s))
    // The recovery's draft is typed: the raw text goes.
    _ = p.askRecovery(s)
    var rec = HardwareDraft()
    rec.devices = [DraftDevice(id: "dev1", uid: "", name: "Clarett")]
    s.studio.recovery = RecoveryDraft(studio: rec.json(), outputTrims: [:])
    XCTAssertTrue(p.follow(s, busy: false))
    XCTAssertNil(p.unreadable)
    // A device (or Live's record) without the optional UID: decoded, not refused by the page's decoder.
    s.studio.recovery = nil
    s.studio.json = #"{"devices":[{"id":"dev1","name":"Clarett"}],"liveDevice":{"name":"Clarett 8Pre"},"modules":[]}"#
    var q = HardwarePage()
    _ = q.follow(s, busy: false)
    XCTAssertNil(q.unreadable)
    XCTAssertEqual(q.draft.devices, [DraftDevice(id: "dev1", uid: "", name: "Clarett")])
    XCTAssertEqual(q.draft.liveDevice, DraftLiveDevice(uid: "", name: "Clarett 8Pre", channel: 1))
    // A readable studio has no raw text.
    var r = HardwarePage()
    _ = r.follow(try snapshot(), busy: false)
    XCTAssertNil(r.unreadable)
    XCTAssertFalse(r.draft.devices.isEmpty)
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
    XCTAssertEqual(HardwarePage.statusLine(es8, s), "not connected: plug it in, or choose another with Change…")
    XCTAssertEqual(HardwarePage.startError(es8, s), "'ES-8' is not connected")
    s.studio.devices[0].status = "error"
    s.studio.devices[0].error = "config: ES-3 needs 44.1 or 48 kHz"
    XCTAssertEqual(HardwarePage.statusLine(es8, s), "config: ES-3 needs 44.1 or 48 kHz")
    s.studio.devices[0].status = "stopped"
    XCTAssertEqual(HardwarePage.statusLine(es8, s), "stopped")
    // A device of the draft the studio does not have yet: as the detected devices find it.
    XCTAssertEqual(HardwarePage.statusLine(DraftDevice(id: "dev2", uid: "", name: "Clarett 8Pre"), s), "connected · not applied yet")
    XCTAssertEqual(HardwarePage.statusLine(DraftDevice(id: "dev2", uid: "", name: "ES-9"), s), "not connected: plug it in, or choose another with Change…")
  }

  /// T18-1: a started draft whose studio another instance changed meanwhile never applies over it silently: the state
  /// says the studio moved and Apply stays off, even with a valid check; Continue with my changes rebases (a new check is due), Revert
  /// takes the new studio.
  func testAStudioAppliedElsewhereStopsApplyUntilRebasedOrReverted() throws {
    var s = try snapshot()
    var p = HardwarePage()
    _ = p.follow(s, busy: false)
    p.edit { $0.liveDevice = DraftLiveDevice() }
    _ = p.nextCheck()
    s.studio.check = StudioCheck(serial: 1, error: "")
    XCTAssertTrue(p.canApply(s))
    var other = HardwareDraft.decode(s.studio.json)
    other.remove("es3")
    s.studio.json = other.json()   // another instance applied this
    XCTAssertFalse(p.follow(s, busy: false))
    XCTAssertEqual(p.state(s), .moved)
    XCTAssertFalse(p.canApply(s), "never over the other instance's studio unasked")
    XCTAssertTrue(p.draft.modules.contains { $0.id == "es3" }, "the edit is kept")
    var q = p
    XCTAssertEqual(q.rebase(s), .checkStudio(serial: 2, studio: q.draft.json()))
    XCTAssertEqual(q.state(s), .pending)
    s.studio.check = StudioCheck(serial: 2, error: "")
    XCTAssertTrue(q.canApply(s), "re-confirmed: applies over the new studio")
    p.revert(s)
    XCTAssertEqual(p.draft, other)
    XCTAssertEqual(p.state(s), .unchanged)
    // Our own Apply's answer is not "moved".
    var r = HardwarePage()
    _ = r.follow(s, busy: false)
    r.edit { $0.remove("es5") }
    _ = r.nextCheck()
    s.studio.check = StudioCheck(serial: 1, error: "")
    r.applied()
    s.studio.json = r.draft.json()
    _ = r.follow(s, busy: true)
    XCTAssertNotEqual(r.state(s), .moved, "the answer to our own Apply")
    _ = r.follow(s, busy: false)
    XCTAssertEqual(r.state(s), .unchanged)
  }

  /// T18-2: recovered output trims go out only for outputs the draft still has (a removed module's would refuse Apply).
  func testRecoveredTrimsFollowTheDraftsOutputs() throws {
    var s = try snapshot()
    s.studio.refused = "modules[1]: unknown type 'esx8md'"
    var p = HardwarePage()
    _ = p.follow(s, busy: false)
    _ = p.askRecovery(s)
    var rec = HardwareDraft()
    rec.devices = [DraftDevice(id: "dev1", uid: "", name: "Clarett")]
    rec.addBase("es8", device: "dev1", link: "adat")
    rec.addBase("es3", device: "dev1")
    s.studio.recovery = RecoveryDraft(studio: rec.json(), outputTrims: ["es8.out1": OutputTrim(scale: 1.02, offset: 0),
                                                                         "es3.out2": OutputTrim(scale: 0.99, offset: 0)])
    _ = p.follow(s, busy: false)
    p.edit { $0.remove("es3") }
    guard case .setStudio(_, _, _, let trims, _) = p.applyCommand(s) else { return XCTFail("not setStudio") }
    XCTAssertEqual(trims, ["es8.out1": OutputTrim(scale: 1.02, offset: 0)])
  }

  /// T18-3: the bridge's device notices under the device they concern: a buffer size not applied under the device it
  /// names, any other under the running device.
  func testDeviceNoticesUnderTheirDevice() throws {
    var s = try snapshot()
    s.bridge.deviceNotices = ["deviceBufferFrames.dev2 is not applied: 'UltraLite-mk5' is Live's device, whose buffer Live sets",
                              "ES-3 is on a drift-corrected sub-device"]
    let es8 = DraftDevice(id: "dev1", uid: "ES8-UID", name: "ES-8")
    let motu = DraftDevice(id: "dev2", uid: "MOTU-UID", name: "UltraLite-mk5")
    XCTAssertEqual(HardwarePage.notices(es8, s), ["ES-3 is on a drift-corrected sub-device"])
    XCTAssertEqual(HardwarePage.notices(motu, s), ["deviceBufferFrames.dev2 is not applied: 'UltraLite-mk5' is Live's device, whose buffer Live sets"])
    s.bridge.deviceNotices = []
    XCTAssertEqual(HardwarePage.notices(es8, s), [])
  }

  /// T18-4: a device record replaced (another interface, the ES-8 moved) keeps its id but not the trim and buffer size
  /// measured for the old one: they read 0 / the device's own and Apply sends the maps without them; an edit made after
  /// the replacement counts; replaced back, the config's values return.
  func testAReplacedDeviceStartsWithoutTheOldTrimAndBuffer() throws {
    var s = try snapshot()
    var p = HardwarePage()
    _ = p.follow(s, busy: false)
    p.edit(trim: "dev1", ms: 2)
    p.edit { $0.moveEs8(link: "adat", uid: "CL-UID", name: "Clarett 8Pre") }
    XCTAssertTrue(p.replaced("dev1"))
    XCTAssertEqual(p.deviceTrim("dev1", s), 0, "not the ES-8's -1.25 nor the edit made for it")
    XCTAssertNil(p.bufferFrames("dev1", s))
    _ = p.nextCheck()
    s.studio.check = StudioCheck(serial: 1, error: "")
    guard case .setStudio(_, let trims, let frames, _, _) = p.applyCommand(s) else { return XCTFail("not setStudio") }
    XCTAssertEqual(trims, [:])
    XCTAssertEqual(frames, [:])
    p.edit(trim: "dev1", ms: 0.5)
    XCTAssertEqual(p.deviceTrim("dev1", s), 0.5)
    p.edit { $0.replaceDevice("dev1", uid: "ES8-UID", name: "ES-8") }
    XCTAssertFalse(p.replaced("dev1"))
    XCTAssertEqual(p.bufferFrames("dev1", s), 128, "the config's again")
  }

  /// Gate F #5: editing a generic interface's volts (or label, or DC flag) keeps its per-jack channels exactly: outputs
  /// [1, 3] stay [1, 3] (a rebuild from the first channel and count would send out 2 to channel 2). Only an explicit
  /// change of a count or a first channel rebuilds that side.
  func testEditingAGenericInterfaceKeepsItsChannelMapUnlessItsLayoutChanges() {
    var p = HardwarePage()
    p.edit { d in
      d.devices = [DraftDevice(id: "dev1", uid: "motu-uid", name: "UltraLite-mk5")]
      _ = d.addGeneric(device: "dev1", outs: 2, ins: 3, outVolts: 10, inVolts: 5, inDc: true)
      d.setChannel("generic", inputs: false, jack: 2, channel: 3)   // outputs [1, 3]
      d.setChannel("generic", inputs: true, jack: 1, channel: 0)    // inputs [0, 2, 3]: in 1 not mapped
    }
    XCTAssertEqual(p.draft.modules[0].outs, [1, 3])
    XCTAssertEqual(p.draft.modules[0].ins, [0, 2, 3])
    // Only the volts, the label and the DC flag change: Done keeps both maps.
    p.openGeneric(device: "dev1", module: "generic")
    p.genericForm?.outVolts = "5"
    p.genericForm?.inVolts = "8.5"
    p.genericForm?.label = "MOTU"
    p.genericForm?.inDc = false
    XCTAssertTrue(p.commitGeneric())
    XCTAssertEqual(p.draft.modules[0].outs, [1, 3])
    XCTAssertEqual(p.draft.modules[0].ins, [0, 2, 3])
    XCTAssertEqual(p.draft.modules[0].outVolts, 5)
    XCTAssertEqual(p.draft.modules[0].inVolts, 8.5)
    XCTAssertEqual(p.draft.modules[0].label, "MOTU")
    XCTAssertEqual(p.draft.modules[0].inDc, false)
    // Opening and pressing Done with nothing changed keeps them too.
    p.openGeneric(device: "dev1", module: "generic")
    XCTAssertTrue(p.commitGeneric())
    XCTAssertEqual(p.draft.modules[0].outs, [1, 3])
    XCTAssertEqual(p.draft.modules[0].ins, [0, 2, 3])
    // An explicit count change rebuilds that side from its first channel; the other side is kept.
    p.openGeneric(device: "dev1", module: "generic")
    p.genericForm?.outs = 3
    XCTAssertTrue(p.commitGeneric())
    XCTAssertEqual(p.draft.modules[0].outs, [1, 2, 3])
    XCTAssertEqual(p.draft.modules[0].ins, [0, 2, 3])
    // An explicit first-channel change likewise.
    p.openGeneric(device: "dev1", module: "generic")
    p.genericForm?.inFirst = 5
    XCTAssertTrue(p.commitGeneric())
    XCTAssertEqual(p.draft.modules[0].outs, [1, 2, 3])
    XCTAssertEqual(p.draft.modules[0].ins, [5, 6, 7])
  }

  /// T18-6: the generic form's volts: a finite number 1-20, else not given (the check then asks for one).
  func testGenericVoltsMustBeFiniteAndInRange() {
    XCTAssertEqual(HardwarePage.volts("8.5"), 8.5)
    XCTAssertEqual(HardwarePage.volts(" 1,5 "), 1.5)
    XCTAssertEqual(HardwarePage.volts("20"), 20)
    for bad in ["nan", "inf", "-inf", "1e400", "25", "0.5", "", "x"] { XCTAssertNil(HardwarePage.volts(bad), bad) }
  }

  /// Hardware page 0.2.1 (step 5): Advanced is closed by default and its open state is view state only: it changes
  /// nothing to apply, and a snapshot (another editor's studio followed) leaves it as the user set it.
  func testAdvancedIsViewStateOnly() throws {
    var s = try snapshot()
    var p = HardwarePage()
    _ = p.follow(s, busy: false)
    XCTAssertFalse(p.advancedOpen, "closed by default")
    p.advancedOpen = true
    XCTAssertFalse(p.changed(s), "nothing to apply")
    XCTAssertEqual(p.state(s), .unchanged)
    var other = HardwareDraft.decode(s.studio.json)
    other.remove("es3")
    s.studio.json = other.json()
    _ = p.follow(s, busy: false)
    XCTAssertEqual(p.draft, other, "the untouched page followed the snapshot")
    XCTAssertTrue(p.advancedOpen, "a snapshot never closes it")
  }
}
