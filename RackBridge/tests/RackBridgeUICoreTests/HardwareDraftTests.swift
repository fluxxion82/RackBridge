import XCTest
@testable import RackBridgeUICore

final class HardwareDraftTests: XCTestCase {
  func topologyA() -> HardwareDraft {
    var d = HardwareDraft()
    d.devices = [DraftDevice(id: "dev1", uid: "es8-uid", name: "ES-8")]
    d.liveDevice = DraftLiveDevice(uid: "clarett-uid", name: "Clarett 8Pre", channel: 1)
    d.addBase("es8", device: "dev1")
    d.addBase("es3", device: "dev1")
    d.addExpander("es5", host: "es8")
    return d
  }

  func testTopologyADefaults() {
    let d = topologyA()
    XCTAssertEqual(d.modules.map(\.id), ["es8", "es3", "es5"])
    XCTAssertEqual(d.modules[0].outs, Array(1...8))
    XCTAssertEqual(d.modules[0].ins, Array(1...4))
    XCTAssertEqual(d.modules[1].outs, Array(9...16))
    XCTAssertEqual(d.modules[2].pair, 4)
    XCTAssertEqual(d.modules[1].label, "ES-3")
  }

  func testIdsAndLabelsComeBackAsTheirType() {
    var d = topologyA()
    d.addBase("es3", device: "dev1")
    XCTAssertEqual(d.modules.last?.id, "es3-2")
    XCTAssertEqual(d.modules.last?.label, "ES-3 2")
    XCTAssertEqual(d.modules.last?.outs, Array(17...24))
    d.remove("es3")
    XCTAssertEqual(d.freeModuleId("es3"), "es3")   // the free id first: old sets find their ports again
    XCTAssertEqual(d.freeDeviceId(), "dev2")
  }

  func testRemovingAHostTakesItsExpanders() {
    var d = topologyA()
    d.addExpander("esx8gt", host: "es5")
    d.addExpander("esx8cv", host: "es5")
    XCTAssertEqual(d.modules.first { $0.id == "esx8gt" }?.header, 2)
    XCTAssertEqual(d.modules.first { $0.id == "esx8cv" }?.header, 3)
    XCTAssertEqual(d.modules.first { $0.id == "esx8cv" }?.range, "calibrated")
    XCTAssertEqual(d.removal("es8"), ["es8", "es5", "esx8gt", "esx8cv"])
    d.remove("es8")
    XCTAssertEqual(d.modules.map(\.id), ["es3"])
  }

  func testJsonRoundTripAndEs9Data() {
    var d = HardwareDraft()
    d.devices = [DraftDevice(id: "dev1", uid: "es9-uid", name: "ES-9")]
    d.addBase("es9", device: "dev1")
    d.addExpander("es5", host: "es9")
    XCTAssertEqual(d.modules[1].dataChannels, [7, 8])
    let back = HardwareDraft.decode(d.json())
    XCTAssertEqual(back, d)
    XCTAssertTrue(d.json().contains("\"type\":\"es9\""))
    XCTAssertEqual(HardwareDraft.decode("not json"), HardwareDraft())
  }

  func testSuggestionsForUnusedExpertSleepersInterfaces() {
    let d = topologyA()
    let s = HardwareSuggestions.suggestions(detected: [DetectedDevice(uid: "es8-uid", name: "ES-8", outputs: 16, inputs: 12),
                                                       DetectedDevice(uid: "es9-uid", name: "ES-9", outputs: 16, inputs: 16),
                                                       DetectedDevice(uid: "c", name: "Clarett 8Pre", outputs: 20, inputs: 20)],
                                            draft: d)
    XCTAssertEqual(s.map(\.text), ["ES-9 (USB, 16 out / 16 in): add an ES-9 here"])
    XCTAssertEqual(s.first?.type, "es9")
  }

  // Amendment 2026-11-09 (Decision 56): the NTX-8CV and a generic interface.
  func testNtxAndGenericInterfaces() {
    var d = HardwareDraft()
    d.devices = [DraftDevice(id: "dev1", uid: "ntx-uid", name: "NTX-8CV"),
                 DraftDevice(id: "dev2", uid: "motu-uid", name: "UltraLite-mk5")]
    d.addBase("ntx8cv", device: "dev1")
    XCTAssertEqual(d.modules[0].outs, Array(1...8))
    XCTAssertEqual(d.modules[0].ins, [])
    XCTAssertEqual(d.modules[0].label, "NTX-8CV")
    XCTAssertEqual(d.addGeneric(device: "dev2", outs: 2, ins: 1, outVolts: 8.5, inVolts: nil), "generic")
    XCTAssertEqual(d.modules[1].outs, [1, 2])
    XCTAssertEqual(d.modules[1].ins, [1])
    XCTAssertEqual(d.modules[1].label, "Interface")
    let json = d.json()
    XCTAssertTrue(json.contains("\"outVolts\":8.5"))
    XCTAssertFalse(json.contains("inVolts"))           // not given: left out (the engine reads it as missing)
    XCTAssertTrue(json.contains("\"inDc\":false"))
    XCTAssertEqual(HardwareDraft.decode(json).modules[1].outVolts, 8.5)
    XCTAssertFalse(HardwareDraft.verifiedTypes.contains("ntx8cv"))
    XCTAssertFalse(HardwareDraft.verifiedTypes.contains("generic"))
    XCTAssertTrue(HardwareDraft.verifiedTypes.contains("es8"))
    for _ in 2...9 { XCTAssertNotNil(d.addGeneric(device: "dev2", outs: 1, ins: 0, outVolts: 5, inVolts: nil)) }
    XCTAssertNil(d.addGeneric(device: "dev2", outs: 1, ins: 0, outVolts: 5, inVolts: nil))   // generic-9 is the last
    let s = HardwareSuggestions.suggestions(detected: [DetectedDevice(uid: "ntx2", name: "NTX-8CV (2)", outputs: 8, inputs: 0)],
                                            draft: d)
    XCTAssertEqual(s.first?.type, "ntx8cv")
    XCTAssertEqual(s.first?.text, "NTX-8CV (2) (USB, 8 out / 0 in): add an NTX-8CV here")
  }

  // Review round 1.
  func testCatalogueDefaultsOnAddAndLinkChange() {
    var d = HardwareDraft()
    d.devices = [DraftDevice(id: "dev1", uid: "c-uid", name: "Clarett 8Pre")]
    d.addBase("es8", device: "dev1", link: "adat")
    XCTAssertEqual(d.modules[0].outs, Array(11...18))   // the catalogue's Clarett ADAT channels, not the first free
    XCTAssertEqual(d.modules[0].ins, Array(13...16))
    d.setLink("es8", "usb")
    XCTAssertEqual(d.modules[0].outs, Array(1...8))
    XCTAssertEqual(d.modules[0].ins, Array(1...4))
    d.setLink("es8", "adat")
    XCTAssertEqual(d.modules[0].outs, Array(11...18))
    XCTAssertEqual(d.modules[0].ins, Array(13...16))
  }

  func testDeviceIdsAreNeverHandedOutTwice() {
    var d = topologyA()
    XCTAssertEqual(d.addDevice(uid: "es9-uid", name: "ES-9"), "dev2")
    XCTAssertEqual(d.nextDeviceId, 3)
    d.removeDevice("dev2")
    XCTAssertEqual(d.freeDeviceId(), "dev3")
    XCTAssertTrue(d.json().contains("\"nextDeviceId\":3"))
    XCTAssertEqual(HardwareDraft.decode(d.json()).freeDeviceId(), "dev3")
  }

  func testSameAsEs8LeavesLiveDeviceOut() {
    var d = topologyA()
    XCTAssertTrue(d.json().contains("\"liveDevice\""))
    d.liveDevice = DraftLiveDevice()   // the picker's "Same as <device>"
    XCTAssertFalse(d.json().contains("liveDevice"))
    XCTAssertEqual(HardwareDraft.decode(d.json()).liveDevice, DraftLiveDevice())
    XCTAssertEqual(d.liveDefaultLabel, "Same as ES-8")
    // A studio without an ES-8 names the device the empty record stands for (F8).
    var g = HardwareDraft()
    g.devices = [DraftDevice(id: "dev1", uid: "m-uid", name: "UltraLite-mk5")]
    XCTAssertEqual(g.liveDefaultLabel, "Same as UltraLite-mk5")
    XCTAssertEqual(HardwareDraft().liveDefaultLabel, "Same as the first device")
  }

  func testMigratedClarettStudioBecomesTopologyA() {
    // The migrated studio: the Clarett with the ES-8 on its ADAT and the ES-5; Live's device the Clarett.
    var d = HardwareDraft()
    d.devices = [DraftDevice(id: "dev1", uid: "", name: "Clarett")]
    d.liveDevice = DraftLiveDevice(uid: "", name: "Clarett", channel: 1)
    d.addBase("es8", device: "dev1", link: "adat")
    d.addExpander("es5", host: "es8")
    // Replace the connected device by the ES-8 on USB, change the link, add the ES-3: Live stays on the Clarett.
    d.replaceDevice("dev1", uid: "es8-uid", name: "ES-8")
    d.setLink("es8", "usb")
    d.addBase("es3", device: "dev1")
    XCTAssertEqual(d.devices, [DraftDevice(id: "dev1", uid: "es8-uid", name: "ES-8")])
    XCTAssertEqual(d.liveDevice.name, "Clarett")
    XCTAssertEqual(d.modules.map(\.id), ["es8", "es5", "es3"])
    XCTAssertEqual(d.modules[0].outs, Array(1...8))
    XCTAssertEqual(d.modules[2].outs, Array(9...16))
    // "Same as <device>" before the replacement: Live's device is written out as the device it stood for.
    var e = HardwareDraft()
    e.devices = [DraftDevice(id: "dev1", uid: "c-uid", name: "Clarett 8Pre")]
    e.addBase("es8", device: "dev1", link: "adat")
    e.replaceDevice("dev1", uid: "es8-uid", name: "ES-8")
    XCTAssertEqual(e.liveDevice, DraftLiveDevice(uid: "c-uid", name: "Clarett 8Pre", channel: 1))
  }

  func testDeviceIdsExhaustAtDev999AndNeverWrap() {
    var d = topologyA()
    d.devices.append(DraftDevice(id: "dev999", uid: "x", name: "X"))
    XCTAssertNil(d.freeDeviceId())
    d.removeDevice("dev999")
    XCTAssertEqual(d.nextDeviceId, HardwareDraft.deviceIdsExhausted)
    let back = HardwareDraft.decode(d.json())
    XCTAssertNil(back.freeDeviceId())   // the engine reads and writes the same sentinel (1000)
    var e = back
    XCTAssertNil(e.addDevice(uid: "y", name: "Y"))
    XCTAssertTrue(d.json().contains("\"nextDeviceId\":1000"))
  }
}

// v9.12 (Task 18 Step 3, specified after Step 1b's blocks): the ES-8's link in one step, the M6 map's explicit repair;
// and the page's edits (labels as the engine counts them, channels, the losses an Apply lists).
extension HardwareDraftTests {
  /// The migrated Clarett studio: dev1 the Clarett, the ES-8 over ADAT on outs 11-18 / ins 13-16, the ES-5, Live the Clarett.
  func migratedClarett() -> HardwareDraft {
    var d = HardwareDraft()
    d.devices = [DraftDevice(id: "dev1", uid: "c-uid", name: "Clarett 8Pre")]
    d.liveDevice = DraftLiveDevice(uid: "c-uid", name: "Clarett 8Pre", channel: 1)
    d.addBase("es8", device: "dev1", link: "adat")
    d.addExpander("es5", host: "es8")
    return d
  }

  /// What M6's Device page left (Step 2b): the ES-8 on USB with the Clarett's ADAT channels, the ES-5.
  func m6Studio() -> HardwareDraft {
    var d = HardwareDraft()
    d.devices = [DraftDevice(id: "dev1", uid: "", name: "ES-8")]
    d.liveDevice = DraftLiveDevice(uid: "", name: "ES-8", channel: 1)
    d.modules = [DraftModule(id: "es8", type: "es8", label: "ES-8", device: "dev1", link: "usb", outs: Array(11...18), ins: Array(13...16)),
                 DraftModule(id: "es5", type: "es5", label: "ES-5", host: "es8", pair: 4)]
    return d
  }

  func testMoveEs8RoundTripAdatUsbAdat() {
    var d = migratedClarett()
    XCTAssertEqual(d.modules[0].outs, Array(11...18))
    d.moveEs8(link: "usb", uid: "es8-uid", name: "ES-8")
    XCTAssertEqual(d.devices, [DraftDevice(id: "dev1", uid: "es8-uid", name: "ES-8")])
    XCTAssertEqual(d.modules[0].link, "usb")
    XCTAssertEqual(d.modules[0].outs, Array(1...8))
    XCTAssertEqual(d.modules[0].ins, Array(1...4))
    XCTAssertEqual(d.modules[1].pair, 4)
    XCTAssertEqual(d.liveDevice, DraftLiveDevice(uid: "c-uid", name: "Clarett 8Pre", channel: 1))
    XCTAssertEqual(HardwareDraft.decode(d.json()), d)
    d.moveEs8(link: "adat", uid: "c-uid", name: "Clarett 8Pre")
    XCTAssertEqual(d.devices, [DraftDevice(id: "dev1", uid: "c-uid", name: "Clarett 8Pre")])
    XCTAssertEqual(d.modules[0].link, "adat")
    XCTAssertEqual(d.modules[0].outs, Array(11...18))
    XCTAssertEqual(d.modules[0].ins, Array(13...16))
    XCTAssertEqual(HardwareDraft.decode(d.json()), d)
    // No ES-8 detected: the USB choice names {uid: "", name: "ES-8"} (the name rule finds it once it is connected).
    let target = HardwareDraft.usbTarget(detected: [DetectedDevice(uid: "c-uid", name: "Clarett 8Pre", outputs: 20, inputs: 20)])
    XCTAssertEqual(target.uid, "")
    XCTAssertEqual(target.name, "ES-8")
    d.moveEs8(link: "usb", uid: target.uid, name: target.name)
    XCTAssertTrue(d.json().contains(#"{"id":"dev1","name":"ES-8","uid":""}"#))
    // A detected plain ES-8 is preferred over a device merely named like one (an aggregate "ES-8 + Clarett").
    let detected = [DetectedDevice(uid: "agg", name: "ES-8 + Clarett", outputs: 36, inputs: 32),
                    DetectedDevice(uid: "es8-uid", name: "ES-8", outputs: 16, inputs: 12)]
    XCTAssertEqual(HardwareDraft.usbTarget(detected: detected).uid, "es8-uid")
    // The link choices: USB, and ADAT behind each detected device that is not an Expert Sleepers USB interface.
    XCTAssertEqual(HardwareDraft.linkChoices(detected: detected + [DetectedDevice(uid: "c-uid", name: "Clarett 8Pre", outputs: 20, inputs: 20)]).map(\.title),
                   ["USB (its own device)", "ADAT behind Clarett 8Pre"])
  }

  func testUsbChannelsRepairOfTheM6Map() {
    let plain = [DetectedDevice(uid: "es8-uid", name: "ES-8", outputs: 16, inputs: 12)]
    var d = m6Studio()
    XCTAssertEqual(d.usbChannelsRepair(detected: plain), "es8")
    d.applyUsbChannelsRepair("es8")
    XCTAssertEqual(d.modules[0].outs, Array(1...8))
    XCTAssertEqual(d.modules[0].ins, Array(1...4))
    XCTAssertEqual(d.modules[1].pair, 4)
    XCTAssertEqual(d.devices, m6Studio().devices)
    XCTAssertEqual(d.liveDevice, m6Studio().liveDevice)
    XCTAssertNil(d.usbChannelsRepair(detected: plain), "repaired: no offer")
    // Another module on those channels: the repair still assigns them exactly (checkStudio then reports the clash).
    var g = m6Studio()
    g.modules.append(DraftModule(id: "generic", type: "generic", label: "Interface", device: "dev1", outs: Array(1...8), ins: [], outVolts: 10))
    g.applyUsbChannelsRepair("es8")
    XCTAssertEqual(g.modules[0].outs, Array(1...8), "not 9-16 (setLink's next free)")
    var i = m6Studio()
    i.modules.append(DraftModule(id: "generic", type: "generic", label: "Interface", device: "dev1", outs: [], ins: Array(1...4), inVolts: 10))
    i.applyUsbChannelsRepair("es8")
    XCTAssertEqual(i.modules[0].ins, Array(1...4))
    // No offer on an aggregate's counts, on a device that is absent, or for the migrated Clarett studio.
    XCTAssertNil(m6Studio().usbChannelsRepair(detected: [DetectedDevice(uid: "agg", name: "ES-8", outputs: 36, inputs: 32)]))
    XCTAssertNil(m6Studio().usbChannelsRepair(detected: []))
    XCTAssertNil(migratedClarett().usbChannelsRepair(detected: [DetectedDevice(uid: "c-uid", name: "Clarett 8Pre", outputs: 16, inputs: 12)]))
  }

  func testLabelsCountUnicodeScalarsAndRefuseBlankAndControls() {
    XCTAssertNil(HardwareDraft.labelError("ES-3 Bass"))
    XCTAssertNil(HardwareDraft.labelError(String(repeating: "é", count: 24)))
    XCTAssertNotNil(HardwareDraft.labelError(String(repeating: "é", count: 25)))
    XCTAssertNotNil(HardwareDraft.labelError(String(repeating: "👍🏽", count: 13)), "26 scalars, 13 characters")
    XCTAssertEqual(HardwareDraft.labelError(""), "The label needs 1 to 24 characters")
    XCTAssertEqual(HardwareDraft.labelError("   "), "The label needs 1 to 24 characters")
    XCTAssertEqual(HardwareDraft.labelError("a\tb"), "The label cannot contain control characters")
    XCTAssertEqual(HardwareDraft.labelError("a\u{7F}"), "The label cannot contain control characters")
    var d = topologyA()
    XCTAssertFalse(d.setLabel("es3", ""), "refused: the draft keeps the old label")
    XCTAssertEqual(d.modules[1].label, "ES-3")
    XCTAssertTrue(d.setLabel("es3", "Bass rack"))
    XCTAssertEqual(d.modules[1].label, "Bass rack")
  }

  func testChannelEditsShiftEveryJackOrOne() {
    var d = topologyA()
    d.setFirstChannel("es3", inputs: false, first: 3)
    XCTAssertEqual(d.modules[1].outs, Array(3...10))
    d.setChannel("es3", inputs: false, jack: 2, channel: 0)
    XCTAssertEqual(d.modules[1].outs?[1], 0, "0: not mapped")
    d.setFirstChannel("es8", inputs: true, first: 5)
    XCTAssertEqual(d.modules[0].ins, Array(5...8))
    d.setPair("es5", 3)
    XCTAssertEqual(d.modules[2].pair, 3)
    XCTAssertEqual(HardwareDraft.summary(d.modules[0], in: d), "outs 1–8 · ins 5–8")
    XCTAssertEqual(HardwareDraft.summary(d.modules[2], in: d), "on pair 5/6")
    d.addExpander("esx8gt", host: "es5")
    XCTAssertEqual(HardwareDraft.summary(d.modules[3], in: d), "header 2")
    XCTAssertEqual(HardwareDraft.summary(d.modules[1], in: d), "outs 3, 0, 5–10")
    // A generic interface's counts and volts.
    d.devices.append(DraftDevice(id: "dev2", uid: "m", name: "MOTU"))
    let id = d.addGeneric(device: "dev2", outs: 2, ins: 0, outVolts: nil, inVolts: nil)!
    d.setGeneric(id, outs: 4, ins: 1, outFirst: 3, inFirst: 1, outVolts: 8.5, inVolts: 10, inDc: true)
    let g = d.modules.last!
    XCTAssertEqual(g.outs, Array(3...6))
    XCTAssertEqual(g.ins, [1])
    XCTAssertEqual(g.outVolts, 8.5)
    XCTAssertEqual(g.inDc, true)
  }

  func testAddChoicesFitTheDeviceAndTheHosts() {
    var d = topologyA()
    XCTAssertEqual(d.expanderChoices(host: "es8"), [], "es8 already has its ES-5")
    XCTAssertEqual(d.expanderChoices(host: "es3"), ["es5"])
    XCTAssertEqual(d.expanderChoices(host: "es5"), ["esx8gt", "esx8cv"])
    for _ in 2...6 { d.addExpander("esx8gt", host: "es5") }
    XCTAssertEqual(d.expanderChoices(host: "es5"), [], "every header taken")
    XCTAssertEqual(d.baseChoices(device: "dev1"), ["es8", "es3", "es9", "es6", "ntx8cv"])
    var e = HardwareDraft()
    e.devices = [DraftDevice(id: "dev1", uid: "m", name: "MOTU")]
    XCTAssertEqual(e.baseChoices(device: "dev1"), ["es8", "es3", "es9", "ntx8cv"], "an ES-6 needs an ES-8 or ES-3 for its clock")
  }

  func testTheInstancesThatLosePorts() {
    let d = topologyA()
    var without = d
    without.remove("es3")
    let ports = [StudioPort(name: "es3.out1", label: "ES-3 out 1", module: "es3", owner: PortOwner(instanceId: 2, label: "Bass", role: "voice", signal: "pitch 1")),
                 StudioPort(name: "es3.out4", label: "ES-3 out 4", module: "es3", owner: PortOwner(instanceId: 3, label: "Lead", role: "cv", signal: "cv 2")),
                 StudioPort(name: "es8.out1", label: "ES-8 out 1", module: "es8", owner: PortOwner(instanceId: 3, label: "Lead", role: "cv", signal: "cv 1")),
                 StudioPort(name: "es3.out2", label: "ES-3 out 2", module: "es3")]
    XCTAssertEqual(without.losses(ports: ports), ["Bass (pitch 1)", "Lead (cv 2)"])
    XCTAssertEqual(d.losses(ports: ports), [])
    XCTAssertEqual(HardwareDraft.lossLine(["Bass (pitch 1)", "Lead (cv 2)"]), "Bass (pitch 1), Lead (cv 2) lose their ports")
    XCTAssertEqual(HardwareDraft.lossLine(["Bass (pitch 1)"]), "Bass (pitch 1) loses its port")
  }
}

extension HardwareDraftTests {
  func testNotesAndTheTree() {
    var d = topologyA()
    d.addExpander("esx8cv", host: "es5")
    XCTAssertEqual(d.tree(device: "dev1").map { "\($0.module.id):\($0.depth)" }, ["es8:0", "es5:1", "esx8cv:2", "es3:0"])
    XCTAssertNil(HardwareDraft.note(d.modules[3]), "calibrated range: no note")
    d.setRange("esx8cv", "wide")
    XCTAssertEqual(HardwareDraft.note(d.modules[3]), "About ±9.1–9.5 V: measure and trim")
    XCTAssertEqual(HardwareDraft.note(DraftModule(id: "generic", type: "generic", label: "I")), HardwareDraft.cablingWarning)
    XCTAssertTrue(HardwareDraft.note(DraftModule(id: "es9", type: "es9", label: "ES-9"))!.hasPrefix("Turn its DC-block filters off"))
    XCTAssertTrue(HardwareDraft.note(DraftModule(id: "es6", type: "es6", label: "ES-6"))!.hasPrefix("An ES-6 mk3 ships"))
    XCTAssertTrue(HardwareDraft.note(DraftModule(id: "ntx8cv", type: "ntx8cv", label: "NTX-8CV"))!.hasPrefix("Tick “Enable audio channel”"))
  }
}
