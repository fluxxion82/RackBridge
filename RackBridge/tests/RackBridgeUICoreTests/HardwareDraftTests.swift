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
    d.modules[1].adatPort = nil   // Phase H: an ES-3 on its interface's own ADAT port does not go with the ES-8
    d.addExpander("esx8gt", host: "es5")
    d.addExpander("esx8cv", host: "es5")
    XCTAssertEqual(d.modules.first { $0.id == "esx8gt" }?.header, 2)
    XCTAssertEqual(d.modules.first { $0.id == "esx8cv" }?.header, 3)
    XCTAssertEqual(d.modules.first { $0.id == "esx8cv" }?.range, "calibrated")
    XCTAssertEqual(d.removal("es8"), ["es8", "es5", "esx8gt", "esx8cv"])
    XCTAssertEqual(d.removalLine("es8"), "Removes ES-8, ES-5, ESX-8GT, ESX-8CV.", "Addition B: every module by name")
    d.remove("es8")
    XCTAssertEqual(d.modules.map(\.id), ["es3"])
  }

  /// Removing a host says how to keep what sits on it, only for what another legal host could take: the ES-5 can go to the
  /// ES-3 (no ES-5 there), its expanders cannot (no other ES-5), a second ES-5 on the ES-3 leaves it nowhere to go.
  func testRemovingAHostSaysHowToKeepWhatSitsOnIt() {
    var d = topologyA()
    d.modules[1].adatPort = nil   // Phase H: the ES-3 on its interface's own ADAT port stays when the ES-8 goes
    d.addExpander("esx8gt", host: "es5")
    XCTAssertEqual(d.movableOnRemoval("es8").map(\.id), ["es5"], "the ESX has no other ES-5")
    XCTAssertEqual(HardwareDraft.removalMoveLine(d.keepableOnRemoval("es8")), "To keep ES-5, change its Connected to first (in its Edit form).")
    XCTAssertEqual(d.movableOnRemoval("es5").map(\.id), [], "no other ES-5 for the ESX")
    XCTAssertNil(HardwareDraft.removalMoveLine(d.keepableOnRemoval("es3")), "nothing sits on the ES-3")
    var onlyEsx = d
    onlyEsx.addExpander("es5", host: "es3")
    XCTAssertEqual(onlyEsx.movableOnRemoval("es8").map(\.id), ["esx8gt"], "the ES-3 has an ES-5 now; the ESX can go to it")
    XCTAssertEqual(HardwareDraft.removalMoveLine(onlyEsx.keepableOnRemoval("es8")), "To keep ESX-8GT, change its Connected to first (in its Edit form).")
    var withSecond = onlyEsx
    withSecond.addBase("es9", device: "dev1")
    XCTAssertEqual(withSecond.movableOnRemoval("es8").map(\.id), ["es5", "esx8gt"], "an ES-9 takes the ES-5, the second ES-5 the ESX")
    XCTAssertEqual(HardwareDraft.removalMoveLine(withSecond.keepableOnRemoval("es8")),
                   "To keep ES-5 or ESX-8GT, change their Connected to first (in their Edit forms).")
    var full = topologyA()
    full.modules[1].adatPort = nil
    full.addExpander("es5", host: "es3")
    XCTAssertEqual(full.movableOnRemoval("es8").map(\.id), [], "both hosts taken")
    XCTAssertEqual(full.movableOnRemoval("es3").map(\.id), [])
    XCTAssertNil(HardwareDraft.removalMoveLine([]))
  }

  /// Gate F fixes (H3, Note 5): the removal note's example is the first port of the module being removed.
  func testRemovalNoteNamesTheRemovedModulesFirstPort() {
    var d = topologyA()
    d.addExpander("esx8gt", host: "es5")
    d.addExpander("esx8cv", host: "es5")
    d.addBase("es6", device: "dev1")
    d.addBase("es3", device: "dev1")
    d.addGeneric(device: "dev1", outs: 0, ins: 2, outVolts: nil, inVolts: 10)
    d.addGeneric(device: "dev1", outs: 4, ins: 0, outVolts: 10, inVolts: nil)
    let note = { (id: String) in HardwareDraft.removalNote(d.modules.first { $0.id == id }!) }
    XCTAssertEqual(note("es3"), "Ports of this module are named after its type (es3.out1); sets that refer to them will show them unresolved, also if you add another module in its place.")
    XCTAssertTrue(note("es8").contains("(es8.out1)"))
    XCTAssertTrue(note("es5").contains("(es5.gate1)"))
    XCTAssertTrue(note("esx8gt").contains("(esx8gt.gate1)"))
    XCTAssertTrue(note("esx8cv").contains("(esx8cv.out1)"))
    XCTAssertTrue(note("es6").contains("(es6.in1)"), "an input-only module: its first input")
    XCTAssertTrue(note("es3-2").contains("(es3-2.out1)"))
    XCTAssertTrue(note("generic").contains("(generic.in1)"), "a generic interface without outputs")
    XCTAssertTrue(note("generic-2").contains("(generic-2.out1)"))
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

  // Review round 1; Phase G: over ADAT the first free channels, whatever the interface's name.
  func testCatalogueDefaultsOnAddAndLinkChange() {
    var d = HardwareDraft()
    d.devices = [DraftDevice(id: "dev1", uid: "c-uid", name: "Clarett 8Pre")]
    d.addGeneric(device: "dev1", outs: 10, ins: 8, outVolts: 10, inVolts: 10, inDc: true)
    d.addBase("es8", device: "dev1", link: "adat")
    XCTAssertEqual(d.modules[1].outs, Array(11...18))   // the first free after the interface's own jacks
    XCTAssertEqual(d.modules[1].ins, Array(9...12))
    d.setLink("es8", "usb")
    XCTAssertEqual(d.modules[1].outs, Array(1...8))
    XCTAssertEqual(d.modules[1].ins, Array(1...4))
    d.setLink("es8", "adat")
    XCTAssertEqual(d.modules[1].outs, Array(11...18))
    XCTAssertEqual(d.modules[1].ins, Array(9...12))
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
    d.liveDevice = DraftLiveDevice()   // the picker's "The same interface"
    XCTAssertFalse(d.json().contains("liveDevice"))
    XCTAssertEqual(HardwareDraft.decode(d.json()).liveDevice, DraftLiveDevice())
    // Hardware page 0.2.1: the empty record reads "The same interface" in every studio (no "Same as ES-8" on an ES-8).
    XCTAssertEqual(d.liveDefaultLabel, "The same interface")
    var g = HardwareDraft()
    g.devices = [DraftDevice(id: "dev1", uid: "m-uid", name: "UltraLite-mk5")]
    XCTAssertEqual(g.liveDefaultLabel, "The same interface")
    XCTAssertEqual(HardwareDraft().liveDefaultLabel, "The same interface")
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
    d.setFirstChannel("es8", inputs: false, first: 11)   // Phase G: v0.1's channels as the engine migrates them, not a default
    d.setFirstChannel("es8", inputs: true, first: 13)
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
    XCTAssertEqual(d.modules[0].outs, Array(1...8), "Phase G: the first free channels, shown in the Edit form to change")
    XCTAssertEqual(d.modules[0].ins, Array(1...4))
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
    // The link choices: USB, and ADAT behind each detected device that is not one Expert Sleepers USB device by its exact
    // name (review h4: the aggregate "ES-8 + Clarett" may have ADAT ports).
    XCTAssertEqual(HardwareDraft.linkChoices(detected: detected + [DetectedDevice(uid: "c-uid", name: "Clarett 8Pre", outputs: 20, inputs: 20)]).map(\.title),
                   ["USB", "ADAT behind ES-8 + Clarett", "ADAT behind Clarett 8Pre"])
  }

  /// An aggregate device with a name of its own that holds a USB ES-8: a new ES-8 on it defaults to ADAT (a plain Clarett
  /// does too, nothing in a name says otherwise), and "USB, inside <interface>" keeps the aggregate and its UID, on the
  /// next free channels, with link usb (the engine's 44.1/48 kHz restriction is ADAT's: its rule keys on the link).
  func testUsbInsideAnotherInterface() {
    var d = HardwareDraft()
    d.devices = [DraftDevice(id: "dev1", uid: "agg-uid", name: "Studio Rig")]
    d.addBase("es3", device: "dev1")
    d.addBase("es8", device: "dev1")
    XCTAssertEqual(d.modules[1].link, "adat", "the default on a name that is not an Expert Sleepers one")
    XCTAssertEqual(d.modules[1].outs, Array(9...16))
    var plain = HardwareDraft()
    plain.devices = [DraftDevice(id: "dev1", uid: "c-uid", name: "Clarett 8Pre")]
    plain.addBase("es8", device: "dev1")
    XCTAssertEqual(plain.modules[0].link, "adat")
    let detected = [DetectedDevice(uid: "agg-uid", name: "Studio Rig", outputs: 36, inputs: 32),
                    DetectedDevice(uid: "es8-uid", name: "ES-8", outputs: 16, inputs: 12)]
    let choices = HardwareDraft.linkChoices(detected: detected, current: ("agg-uid", "Studio Rig"))
    XCTAssertEqual(choices.map(\.title), ["USB", "ADAT behind Studio Rig", "USB, inside Studio Rig"])
    XCTAssertEqual(HardwareDraft.linkTitle(d.modules[1], interface: "Studio Rig"), "ADAT behind Studio Rig")
    let inside = choices[2]
    XCTAssertEqual(inside.link, "usb")
    d.moveEs8(link: inside.link, uid: inside.uid, name: inside.name, id: "es8")
    XCTAssertEqual(d.devices, [DraftDevice(id: "dev1", uid: "agg-uid", name: "Studio Rig")], "the aggregate stays, with its UID")
    XCTAssertEqual(d.modules[1].link, "usb", "no ADAT: its rate restriction is gone")
    XCTAssertEqual(d.modules[1].outs, Array(9...16), "the next free ones on that interface")
    XCTAssertEqual(d.modules[1].ins, Array(1...4))
    XCTAssertEqual(HardwareDraft.linkTitle(d.modules[1], interface: "Studio Rig"), "USB, inside Studio Rig")
    XCTAssertTrue(d.json().contains(#""link":"usb""#))
    XCTAssertTrue(d.guessed.contains("es8"), "still a guess to check")
    // Plain "USB" is still the ES-8 itself, and back to ADAT works.
    XCTAssertEqual(HardwareDraft.linkTitle(DraftModule(id: "es8", type: "es8", label: "ES-8", device: "dev1", link: "usb"), interface: "ES-8"), "USB")
    d.moveEs8(link: "adat", uid: "agg-uid", name: "Studio Rig")
    XCTAssertEqual(d.modules[1].link, "adat")
    // No "inside" choice when the ES-8 sits on an Expert Sleepers interface, or with no current interface.
    XCTAssertEqual(HardwareDraft.linkChoices(detected: detected, current: ("es8-uid", "ES-8")).map(\.title), ["USB", "ADAT behind Studio Rig"])
    XCTAssertEqual(HardwareDraft.linkChoices(detected: detected).map(\.title), ["USB", "ADAT behind Studio Rig"])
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

  /// M7 Task 22: the HIL rig's frozen fixtures of M6's file (scripts/hil/fixtures). Its studio as `bridge_cli
  /// --print-studio` printed it is m6Studio's and offers the repair on a plain ES-8; the repair gives the studio of
  /// config-v2-m6-es8.repaired.v3.json; the aggregate named like an ES-8 is never offered it.
  func testTheHilFixturesOfTheM6File() throws {
    var dir = URL(fileURLWithPath: #filePath)
    for _ in 0..<4 { dir.deleteLastPathComponent() }   // HardwareDraftTests.swift, RackBridgeUICoreTests, tests, RackBridge
    dir.appendPathComponent("scripts/hil/fixtures")
    func studio(_ name: String) throws -> HardwareDraft {
      let read = HardwareDraft.read(try String(contentsOf: dir.appendingPathComponent(name), encoding: .utf8))
      return try XCTUnwrap(read.draft, read.why ?? name)
    }
    let plain = [DetectedDevice(uid: "es8-uid", name: "ES-8", outputs: 16, inputs: 12)]
    var m6 = try studio("config-v2-m6-es8.v3.expected.json")
    XCTAssertEqual(m6.devices, m6Studio().devices)
    XCTAssertEqual(m6.liveDevice, m6Studio().liveDevice)
    XCTAssertEqual(m6.modules, m6Studio().modules)
    XCTAssertEqual(m6.usbChannelsRepair(detected: plain), "es8")
    m6.applyUsbChannelsRepair("es8")
    XCTAssertEqual(m6, try studio("config-v2-m6-es8.repaired.v3.json"))
    XCTAssertNil(m6.usbChannelsRepair(detected: plain))
    let agg = try studio("config-v2-aggregate-es8.v3.expected.json")
    XCTAssertEqual(agg.modules[0].outs, Array(11...18))
    XCTAssertNil(agg.usbChannelsRepair(detected: [DetectedDevice(uid: "agg", name: "ES-8 + Clarett", outputs: 36, inputs: 32)]))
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
    XCTAssertEqual(HardwareDraft.moduleLine(d.modules[0], in: d), "8 outputs, 4 inputs · USB, channels 1–8 / 5–8")
    XCTAssertEqual(HardwareDraft.moduleLine(d.modules[2], in: d), "8 gates · on ES-8 (uses its output 5)")
    d.addExpander("esx8gt", host: "es5")
    XCTAssertEqual(HardwareDraft.moduleLine(d.modules[3], in: d), "8 gates · on ES-5, header 2")
    XCTAssertEqual(HardwareDraft.moduleLine(d.modules[1], in: d), "8 outputs · channels 3, 0, 5–10")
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

  /// Phase H: the flat Add a module list on topology A (an ES-8 on USB with an ES-3 and an ES-5): what can still be
  /// connected is enabled; an ESX is offered once an ES-5 has a free header.
  func testAddChoicesFitTheDeviceAndTheHosts() {
    var d = topologyA()
    func enabled(_ d: HardwareDraft) -> [String] { d.addChoices(device: "dev1").filter { $0.why == nil }.map(\.type) }
    XCTAssertEqual(enabled(d), ["es5", "es6", "esx8gt", "esx8cv"], "the ES-3 can take an ES-5; the ES-8's ADAT out has its ES-3")
    for _ in 2...6 { d.addExpander("esx8gt", host: "es5") }
    d.addExpander("es5", host: "es3")
    XCTAssertEqual(enabled(d), ["es6", "esx8gt", "esx8cv"], "the ES-3's ES-5 has free headers")
    var e = HardwareDraft()
    e.devices = [DraftDevice(id: "dev1", uid: "m", name: "MOTU")]
    XCTAssertEqual(enabled(e), ["es8", "es9", "es3", "ntx8cv", "generic"], "an ES-6 needs an ES-8 or ES-3 for its clock")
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

  /// T18-5: a default label no module uses: remove the ES-3, keep "ES-3 2", add an ES-3: "ES-3" again, never a second
  /// "ES-3 2"; a module renamed to a default label pushes the next one on.
  func testDefaultLabelsAreFree() {
    var d = topologyA()
    d.addBase("es3", device: "dev1")
    XCTAssertEqual(d.modules.last?.label, "ES-3 2")
    d.remove("es3")
    d.addBase("es3", device: "dev1")
    XCTAssertEqual(d.modules.last?.id, "es3")
    XCTAssertEqual(d.modules.last?.label, "ES-3", "not \"ES-3 2\" twice")
    d.addBase("es3", device: "dev1")
    XCTAssertEqual(d.modules.last?.label, "ES-3 3")
    XCTAssertEqual(Set(d.modules.map(\.label)).count, d.modules.count, "every label once")
    var e = topologyA()
    e.setLabel("es8", "ES-3")
    XCTAssertEqual(e.defaultLabel("es3"), "ES-3 2", "ES-3 is taken (by the renamed ES-8)")
    XCTAssertEqual(e.defaultLabel("esx8cv"), "ESX-8CV")
  }

  /// T18-7, T18-8: where the catalogue knows an ES-8's jacks for its link (USB: outs 1-8, ins 1-4) they are assigned
  /// exactly, as the M6 repair does, whatever else sits on those channels: checkStudio reports the clash
  /// (studio_commands_test), never a silent move to other channels. Over ADAT (Phase G: behind any interface) the
  /// device's next free channels.
  func testEs8LinksTakeTheirJacksExactly() {
    // USB with a generic interface already on outputs 1-8 and inputs 1-4 of the device.
    var d = HardwareDraft()
    d.devices = [DraftDevice(id: "dev1", uid: "c-uid", name: "Clarett 8Pre")]
    d.addGeneric(device: "dev1", outs: 8, ins: 4, outVolts: 10, inVolts: 10, inDc: true)
    d.addBase("es8", device: "dev1", link: "adat")
    XCTAssertEqual(d.modules[1].outs, Array(9...16))
    d.moveEs8(link: "usb", uid: "es8-uid", name: "ES-8")
    XCTAssertEqual(d.modules[1].outs, Array(1...8), "the ES-8's own jacks, not outs 9-16")
    XCTAssertEqual(d.modules[1].ins, Array(1...4))
    XCTAssertEqual(d.modules[0].outs, Array(1...8), "the generic interface keeps its channels: the check names the clash")
    // Topology A (ES-8 on USB, ES-3 on 9-16, the ES-5) moved behind the Clarett over ADAT: the ES-8 on the free 1-8,
    // the ES-3 keeps 9-16, the ES-5 follows its host.
    var a = topologyA()
    a.moveEs8(link: "adat", uid: "c-uid", name: "Clarett 8Pre")
    XCTAssertEqual(a.modules.first { $0.id == "es8" }?.outs, Array(1...8))
    XCTAssertEqual(a.modules.first { $0.id == "es8" }?.ins, Array(1...4))
    XCTAssertEqual(a.modules.first { $0.id == "es3" }?.outs, Array(9...16))
    XCTAssertEqual(a.modules.first { $0.id == "es5" }?.host, "es8")
    XCTAssertEqual(a.modules.first { $0.id == "es5" }?.pair, 4)
    XCTAssertEqual(a.devices, [DraftDevice(id: "dev1", uid: "c-uid", name: "Clarett 8Pre")])
    // ADAT behind an interface the catalogue does not know: the next free channels.
    var m = topologyA()
    m.moveEs8(link: "adat", uid: "m-uid", name: "UltraLite-mk5")
    XCTAssertEqual(m.modules.first { $0.id == "es8" }?.outs, Array(1...8))
    m.setLink("es3", "usb")   // not an ES-8: nothing changes
    XCTAssertEqual(m.modules.first { $0.id == "es3" }?.outs, Array(9...16))
  }

  /// T18-8: the draft's output ports a recovered output trim can name (`trimmableOutputs`): every output of a base module
  /// and of an ESX-8CV, no gate (ES-5, ESX-8GT).
  func testTrimmableOutputs() {
    var d = topologyA()
    d.addExpander("esx8cv", host: "es5")
    d.addExpander("esx8gt", host: "es5")
    d.addGeneric(device: "dev1", outs: 2, ins: 1, outVolts: 8.5, inVolts: 10)
    let t = d.trimmableOutputs()
    XCTAssertTrue(t.isSuperset(of: (1...8).map { "es8.out\($0)" } + (1...8).map { "es3.out\($0)" } + (1...8).map { "esx8cv.out\($0)" }))
    XCTAssertTrue(t.contains("generic.out2"))
    XCTAssertFalse(t.contains("generic.out3"))
    XCTAssertFalse(t.contains { $0.hasPrefix("es5.") || $0.hasPrefix("esx8gt.") || $0.contains(".in") })
    XCTAssertEqual(t.count, 26)
  }
}
