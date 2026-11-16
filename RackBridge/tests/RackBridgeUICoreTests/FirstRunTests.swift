import XCTest
@testable import RackBridgeUICore

/// Phase G (setup for anyone's rig): the editor on a new install (the plug-in's first-run setup: no interface, no
/// module, the bridge's "config: the studio has no device"), the page's model for adding and for Change…, and every
/// first-run text read as a stranger reads it.
final class FirstRunTests: XCTestCase {
  /// The snapshot a new install gives: snapshot-no-device with the first-run setup (studioJson of an empty studio),
  /// the bridge's start refused for want of a device, and `detected` connected.
  private func firstRun(_ detected: [DetectedDeviceStatus] = [
    DetectedDeviceStatus(uid: "ES8-UID", name: "ES-8", outputs: 16, inputs: 12, rate: 48000),
    DetectedDeviceStatus(uid: "MB-UID", name: "MacBook Pro Speakers", outputs: 2, inputs: 0, rate: 48000),
  ]) throws -> Snapshot {
    var s = try Fixture.snapshot(Fixture.noDevice)
    s.studio.json = #"{"devices":[],"liveDevice":{"channel":1,"name":"","uid":""},"modules":[],"nextDeviceId":1}"#
    s.studio.devices = []
    s.studio.ports = []
    s.inputs.ports = []
    s.instanceDevice = ""
    s.liveDevice = LiveDeviceRef()
    s.bridge.state = .error
    s.bridge.error = "config: the studio has no device"
    s.bridge.device = ""
    s.bridge.liveDevice = ""
    s.devices = detected
    return s
  }

  func testTheFirstRunSaysWhatToDo() throws {
    let s = try firstRun()
    XCTAssertEqual(RackProblem(s), .noInterface)
    let n = try XCTUnwrap(Notices.list(for: s).first)
    XCTAssertEqual(n.id, "noInterface")
    XCTAssertEqual(n.level, .warning, "a new install is not an error")
    XCTAssertEqual(n.text, "No audio interface is chosen yet, so nothing plays. Choose the one RackBridge plays on.")
    XCTAssertEqual(n.action, .show(.setup(focus: .audioInterface)))
    XCTAssertEqual(StatusText.statusLine(s.bridge), "Not set up · no audio interface chosen yet")
    XCTAssertEqual(StatusText.instanceLine(s.bridge), "Not set up · no audio interface chosen yet")
    XCTAssertTrue(StatusText.notSetUp(s.bridge))
    var other = s.bridge
    other.error = "device 'ES-8' not found"
    XCTAssertFalse(StatusText.notSetUp(other))
    let draft = HardwareDraft.decode(s.studio.json)
    XCTAssertTrue(draft.devices.isEmpty)
    XCTAssertEqual(SetupSteps.lines(s, draft: draft), [
      "1. Below, add the interface RackBridge plays on: an ES-8 or ES-9 with its module in one step, any other as an interface.",
      "2. After adding the interface, add its modules under Modules. Each opens with what it is connected to and the channels it uses: change them if yours differ.",
      "3. Under Live plays on, choose the interface Live plays on. Then press Apply setup.",
    ])
    XCTAssertEqual(SetupSteps.lines(try firstRun([]), draft: draft).first,
                   "1. Connect the audio interface RackBridge plays on. It is listed below once connected.")
    var added = draft
    _ = added.addDevice(uid: "ES8-UID", name: "ES-8")
    XCTAssertEqual(SetupSteps.lines(s, draft: added), [
      "1. Under Modules, add each module connected to ES-8. Each opens with what it is connected to and the channels it uses: change them if yours differ.",
      "2. Under Live plays on, choose the interface Live plays on. Then press Apply setup.",
    ], "an interface added: no Change… to press, the steps that remain")
    let o = RackOverview(s)
    XCTAssertEqual(o.interfaces, [])
    XCTAssertNil(o.live)
    XCTAssertEqual(o.recovery?.button, "Edit setup")
    XCTAssertEqual(o.empty, "No modules yet. Edit setup adds your audio interface and its modules.")
  }

  /// Each connected interface is offered; an ES-8 or ES-9 by its name with its module in one click; any other as an
  /// interface (its own DC-coupled jacks a second choice). Nothing is added without a click.
  func testEachConnectedInterfaceIsOffered() throws {
    let s = try firstRun([DetectedDeviceStatus(uid: "ES8-UID", name: "ES-8", outputs: 16, inputs: 12, rate: 48000),
                          DetectedDeviceStatus(uid: "ES9-UID", name: "ES-9", outputs: 16, inputs: 14, rate: 48000),
                          DetectedDeviceStatus(uid: "MOTU-UID", name: "UltraLite-mk5", outputs: 22, inputs: 18, rate: 48000)])
    let rows = HardwareDraft.decode(s.studio.json).interfaceSection(detected: HardwarePage.detected(s)).addRows
    XCTAssertEqual(rows.map(\.title), ["ES-8 · 16 out / 12 in", "ES-9 · 16 out / 14 in", "UltraLite-mk5 · 22 out / 18 in"])
    XCTAssertEqual(rows.map { $0.suggestion?.title }, ["Add an ES-8 here", "Add an ES-9 here", nil])
    XCTAssertEqual(rows.map(\.generic), [false, false, true])
    var p = HardwarePage()
    _ = p.follow(s, busy: false)
    XCTAssertTrue(p.draft.devices.isEmpty, "nothing added by itself")
    XCTAssertEqual(HardwareText.addAsInterface, "Add as interface")
    XCTAssertEqual(HardwareText.addOwnJacks, "Add, using its own jacks (DC-coupled)…")
    XCTAssertEqual(HardwareText.noneConnected,
                   "No audio interface is connected. Connect one: modules are added to an interface, so none can be added before.")
  }

  /// A module added (the Add menu, an Add row's suggestion) opens in its Edit form, where what it assumed is shown.
  func testAnAddedModuleOpensInItsEditForm() throws {
    var p = HardwarePage()
    _ = p.follow(try firstRun(), busy: false)
    p.add { d in d.addDevice(uid: "ES8-UID", name: "ES-8").map { d.addBase("es8", device: $0) } }
    XCTAssertEqual(p.editing, "es8")
    XCTAssertEqual(p.draft.modules.map(\.id), ["es8"])
    p.removing = "es8"
    p.add { $0.addExpander("es5", host: "es8") }
    XCTAssertEqual(p.editing, "es5")
    XCTAssertNil(p.removing, "a pending removal is dropped: the page shows one thing at a time")
    p.add { _ in nil }
    XCTAssertEqual(p.editing, "es5", "nothing added: the open form stays")
  }

  /// Nothing added on a clean page: the page holds no edit afterwards, so another editor's Apply is followed, not
  /// reported as a conflict (moved).
  func testANilAddOnACleanPageHoldsNoEdit() throws {
    let s = try firstRun()
    var p = HardwarePage()
    _ = p.follow(s, busy: false)
    p.add { _ in nil }
    XCTAssertFalse(p.holdsEdit(s), "nothing added: the page is as clean as before")
    var applied = s   // another editor applied an ES-8
    var d = HardwareDraft.decode(s.studio.json)
    if let id = d.addDevice(uid: "ES8-UID", name: "ES-8") { d.addBase("es8", device: id) }
    applied.studio.json = d.json()
    XCTAssertFalse(p.moved(applied), "no edit of this page's: not a conflict")
    _ = p.follow(applied, busy: false)
    XCTAssertEqual(p.draft.modules.map(\.id), ["es8"], "the other editor's setup is followed")
  }

  /// Change… under existing modules: one sentence at the interface when the chosen one cannot hold them, until the user
  /// keeps the modules or starts the interface empty; a later Change… asks again.
  func testChangeToAnInterfaceThatCannotHoldTheModules() throws {
    let s = try Fixture.snapshot(Fixture.studioA)   // dev1: the ES-8 (ES-8, ES-3, ES-5 on it)
    var detected = HardwarePage.detected(s)
    detected.append(DetectedDevice(uid: "MB-UID", name: "MacBook Pro Speakers", outputs: 2, inputs: 0))
    var p = HardwarePage()
    _ = p.follow(s, busy: false)
    XCTAssertNil(p.misfit("dev1", detected: detected), "the applied record: the plug-in's own check speaks for it")
    p.edit { $0.replaceDevice("dev1", uid: "MB-UID", name: "MacBook Pro Speakers") }
    let speakers = "MacBook Pro Speakers has 2 outputs; the modules below use outputs up to 16: Apply setup waits until they "
      + "fit. It has no inputs, so theirs will not arrive."
    XCTAssertEqual(p.misfit("dev1", detected: detected), speakers)
    p.keepModules("dev1")
    XCTAssertNil(p.misfit("dev1", detected: detected), "kept: today's behaviour, the Rack bar names the error")
    detected.append(DetectedDevice(uid: "MB2-UID", name: "USB Audio", outputs: 4, inputs: 0))
    p.edit { $0.replaceDevice("dev1", uid: "MB2-UID", name: "USB Audio") }
    XCTAssertEqual(p.misfit("dev1", detected: detected),
                   "USB Audio has 4 outputs; the modules below use outputs up to 16: Apply setup waits until they fit. It has no "
                   + "inputs, so theirs will not arrive.", "another interface chosen: asked again")
    // Review round 1: back to an interface whose modules were kept: asked again (the choice was for that Change…).
    p.keepModules("dev1")
    p.edit { $0.replaceDevice("dev1", uid: "MB-UID", name: "MacBook Pro Speakers") }
    XCTAssertEqual(p.misfit("dev1", detected: detected), speakers, "A → B, keep, → C, keep, → B: asked again")
    p.edit { $0.setLabel("es8", "Rack A") }
    XCTAssertEqual(p.misfit("dev1", detected: detected), speakers, "an edit that changes no record keeps the question open")
    p.keepModules("dev1")
    p.edit { $0.setLabel("es8", "ES-8") }
    XCTAssertNil(p.misfit("dev1", detected: detected), "nor does it bring a kept one back")
    XCTAssertEqual(p.emptyLosses("dev1", s), ["Drums é (clock)", "Mod (cv1)"], "the instances holding the ES-3's jacks")
    var held = s
    held.studio.ports[0].owner = PortOwner(instanceId: 9, label: "Bass", role: "voice", signal: "pitch 1")
    XCTAssertEqual(p.emptyLosses("dev1", held), ["Bass (pitch 1)", "Drums é (clock)", "Mod (cv1)"])
    p.edit { $0.emptyDevice("dev1") }
    XCTAssertNil(p.misfit("dev1", detected: detected), "empty: nothing to hold")
    XCTAssertEqual(p.draft.modules.map(\.id), ["generic"], "the MOTU's interface stays")
    p.revert(s)
    p.edit { $0.replaceDevice("dev1", uid: "MB-UID", name: "MacBook Pro Speakers") }
    XCTAssertNotNil(p.misfit("dev1", detected: detected), "Revert forgets a kept choice")
  }

  /// Advanced holds only Live's output channel now; a module's channels and pair are in its Edit form, whose mark opens
  /// that form. The check's error stands beside the fields of the module it names.
  func testAdvancedHoldsOnlyLivesChannel() throws {
    var s = try Fixture.snapshot(Fixture.studioA)
    s.config.deviceTrimMs = [:]
    s.config.deviceBufferFrames = [:]
    var p = HardwarePage()
    _ = p.follow(s, busy: false)
    p.edit { $0.setFirstChannel("es3", inputs: false, first: 17); $0.setPair("es5", 2) }
    XCTAssertFalse(p.custom(s).advanced, "channels and pairs no longer open Advanced")
    XCTAssertEqual(p.custom(s).moduleFields("es3"), ["channels"], "the module's mark stays")
    p.showModule("es3")
    XCTAssertEqual(p.editing, "es3")
    XCTAssertFalse(p.advancedOpen)
    XCTAssertEqual(HardwarePage.Custom.editAccessibility(["channels"], module: "ES-3"), "Edit ES-3: channels")
    p.edit { $0.liveDevice.channel = 3 }
    XCTAssertTrue(p.custom(s).advanced)
    XCTAssertEqual(HardwarePage.AdvancedTarget.live, "advanced.live")
    // The check's error beside the module it names.
    let es3 = try XCTUnwrap(p.draft.modules.first { $0.id == "es3" })
    let es5 = try XCTUnwrap(p.draft.modules.first { $0.id == "es5" })
    _ = p.nextCheck()
    s.studio.check = StudioCheck(serial: p.serial, error: "ES-3 out 1 is mapped to device output 17, but the device has 16 outputs")
    XCTAssertEqual(p.fieldError(es3, s), "ES-3 out 1 is mapped to device output 17, but the device has 16 outputs")
    XCTAssertNil(p.fieldError(es5, s))
    s.studio.check = StudioCheck(serial: p.serial, error: "")
    XCTAssertNil(p.fieldError(es3, s))
  }

  /// Every first-run text, read by someone who has never seen the owner's rig: no "Clarett", no page names, no "studio".
  func testFirstRunTextsNameNoOnesRig() throws {
    let s = try firstRun()
    var texts = Notices.list(for: s).map(\.text) + Notices.list(for: s, rack: true).map(\.text)
    texts += SetupSteps.lines(s, draft: HardwareDraft()) + SetupSteps.lines(try firstRun([]), draft: HardwareDraft())
    texts += [StatusText.statusLine(s.bridge), RackOverview.emptyText, HardwareDraft.emptyInterfaceLine, HardwareText.noneConnected,
              HardwareText.addAsInterface, HardwareText.addOwnJacks, HardwareText.recover, HardwareText.recoverLine,
              HardwareText.liveChannelLine, HardwareText.pairLine(host: "ES-3", hostType: "es3", pair: 4),
              HardwareText.pairLine(host: "ES-8", hostType: "es8", pair: 4), HardwareText.es9DataLine,
              HardwareText.channelsLine, HardwareText.detectedDevicesLine, HardwareText.adatLine("UltraLite-mk5"), HardwareText.startEmpty, HardwareText.keepModules,
              HardwareText.removeInterface, HardwareInfo.modules, HardwareInfo.advanced]
    for t in texts {
      XCTAssertFalse(t.contains("Clarett"), t)
      XCTAssertFalse(t.lowercased().contains("studio"), t)
      for page in ["Hardware page", "Device page", "Ports page", "Calibrate page"] { XCTAssertFalse(t.contains(page), t) }
    }
    // Review round 1: the recovery promises only what it does (the settings from before 0.2.0 if kept, else empty).
    XCTAssertEqual(HardwareText.recover, "Start a new draft")
    XCTAssertEqual(HardwareText.recoverLine, "Uses your settings from before 0.2.0 if they were kept; otherwise the draft starts "
                   + "empty. Nothing is applied until Apply setup.")
    XCTAssertEqual(HardwareText.pairLine(host: "ES-3", hostType: "es3", pair: 4),
                   "Set it as the ES-5 is connected to ES-3 (on an ES-3 the ES-5's jumper picks the pair; factory: outputs 7 "
                   + "and 8). ES-3's output 7 (and 8 with an expander on header 4, 5 or 6) then carries the ES-5's data, not CV.")
    XCTAssertEqual(HardwareText.pairLine(host: "Rack A", hostType: "es8", pair: 2),
                   "Set it as the ES-5 is connected to Rack A. Rack A's output 3 (and 4 with an expander on header 4, 5 or 6) "
                   + "then carries the ES-5's data, not CV.")
  }
}
