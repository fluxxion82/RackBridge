import XCTest
@testable import RackBridgeUICore

/// Phase H ("Connected to", config v4): every module's form says what it is connected to, exactly as the setup records
/// it (an ES-6's header in `host`; the ADAT port of an ES-3, an ES-6 or a standalone ES-8 in `adatPort`), and offers only
/// what is physically possible for its type in this setup (Expert Sleepers' manuals: an ES-8 or ES-9 is its own USB audio
/// device; an ES-3 or a standalone ES-8 sits on an ADAT out, an ES-8's or an interface's; an ES-5 on the header of an
/// ES-8, ES-3 or ES-9; an ES-6 on the header of an ES-8 or ES-3, one each, its lightpipe into an ADAT input; an ESX on
/// an ES-5 header; an ES-9's optical ports are S/PDIF). Changing it records the new wiring and sets again what depends on
/// it; ADAT channels are allocated as whole banks of eight with each jack at its position.
final class ConnectedToTests: XCTestCase {
  private let es8Usb = DetectedDevice(uid: "es8-uid", name: "ES-8", outputs: 16, inputs: 12)
  private let clarett = DetectedDevice(uid: "cl-uid", name: "Clarett 8Pre", outputs: 26, inputs: 20)

  /// ES-8 on USB, an ES-3 on its ADAT out, an ES-5 on the ES-3, an ES-6 on the ES-8's header and ADAT input, an ESX-8CV
  /// on the ES-5.
  private func rig() -> HardwareDraft {
    var d = HardwareDraft()
    d.devices = [DraftDevice(id: "dev1", uid: "es8-uid", name: "ES-8")]
    d.addBase("es8", device: "dev1")
    d.addBase("es3", device: "dev1")
    d.addExpander("es5", host: "es3")
    d.addBase("es6", device: "dev1")
    d.addExpander("esx8cv", host: "es5")
    return d
  }

  private func titles(_ d: HardwareDraft, _ id: String, _ detected: [DetectedDevice] = []) -> [String] {
    d.connectionChoices(id, detected: detected).map(\.title)
  }

  private func m(_ d: HardwareDraft, _ id: String) -> DraftModule { d.modules.first { $0.id == id }! }

  /// What each module is connected to is what it records: adding fills the wiring in, the form reads it back.
  func testEachModuleSaysWhatItRecords() {
    let d = rig()
    XCTAssertEqual(m(d, "es3").adatPort, "es8", "an ES-3 added beside an ES-8 on USB records its ADAT out")
    XCTAssertEqual(m(d, "es3").outs, Array(9...16), "the ES-8's ADAT bank: its outputs 9–16")
    XCTAssertEqual(m(d, "es6").host, "es8")
    XCTAssertEqual(m(d, "es6").adatPort, "es8")
    XCTAssertEqual(m(d, "es6").ins, Array(5...10), "the ES-8's ADAT input bank, positions 1–6")
    XCTAssertEqual(d.connection("es8")?.title, "USB (its own audio device)")
    XCTAssertEqual(d.connection("es3"), HardwareDraft.Connection(id: "port:es8", title: "ADAT out of ES-8"))
    XCTAssertEqual(d.connection("es5")?.title, "header of ES-3")
    XCTAssertEqual(d.connection("es6"), HardwareDraft.Connection(id: "host:es8", title: "header of ES-8"))
    XCTAssertEqual(d.lightpipe("es6"), HardwareDraft.Connection(id: "port:es8", title: "ADAT input of ES-8"))
    XCTAssertEqual(d.connection("esx8cv")?.title, "header of ES-5")
    var c = HardwareDraft()
    c.devices = [DraftDevice(id: "dev1", uid: "cl-uid", name: "Clarett 8Pre")]
    c.addBase("es8", device: "dev1")
    c.addBase("es3", device: "dev1")
    _ = c.addGeneric(device: "dev1", outs: 2, ins: 0, outVolts: 10, inVolts: nil)
    XCTAssertEqual(c.connection("es8"), HardwareDraft.Connection(id: "adat:cl-uid", title: "ADAT out of Clarett 8Pre"),
                   "an ES-8 in standalone mode on the interface's own ADAT port")
    XCTAssertEqual(c.connection("es3"), HardwareDraft.Connection(id: "dev:dev1", title: "ADAT out of Clarett 8Pre"))
    XCTAssertNil(m(c, "es3").adatPort)
    XCTAssertEqual(c.connection("generic")?.title, "its own jacks (Clarett 8Pre)")
    var n = HardwareDraft()
    n.devices = [DraftDevice(id: "dev1", uid: "es9", name: "ES-9"), DraftDevice(id: "dev2", uid: "agg", name: "Studio Aggregate")]
    n.addBase("es9", device: "dev1")
    n.addBase("ntx8cv", device: "dev2")
    XCTAssertEqual(n.connection("es9")?.title, "USB (its own audio device)")
    XCTAssertEqual(n.connection("ntx8cv")?.title, "USB, inside Studio Aggregate")
    XCTAssertNil(n.connection("nothing"))
  }

  /// Only what is physically possible is offered: an ES-8's ADAT out feeds one ES-3 (or standalone ES-8), its ADAT input
  /// takes one ES-6 (or standalone ES-8); an interface's own ADAT port is offered only where one may exist (not on an
  /// ES-8, ES-9 or NTX-8CV record); an ES-6 the header of any ES-8 or ES-3 whose ES-6 header is free.
  func testOnlyWhatIsPhysicallyPossibleIsOffered() {
    var d = rig()
    d.devices.append(DraftDevice(id: "dev2", uid: "cl-uid", name: "Clarett 8Pre"))
    d.addBase("es3", device: "dev2")
    XCTAssertEqual(titles(d, "es3"), ["ADAT out of ES-8", "ADAT out of Clarett 8Pre"], "never \"ADAT out of\" the ES-8 record itself")
    XCTAssertEqual(titles(d, "es3-2"), ["ADAT out of Clarett 8Pre"], "the ES-8's ADAT out feeds the first ES-3 already")
    XCTAssertEqual(titles(d, "es6"), ["header of ES-8", "header of ES-3", "header of ES-3 2"])
    XCTAssertEqual(d.lightpipeChoices("es6").map(\.title), ["ADAT input of ES-8"], "the ES-8 record has no ADAT input but the ES-8's")
    XCTAssertEqual(titles(d, "es5", [es8Usb, clarett]), ["header of ES-8", "header of ES-3", "header of ES-3 2"])
    XCTAssertEqual(titles(d, "es8", [es8Usb, clarett]), ["USB (its own audio device)", "ADAT out of Clarett 8Pre"])
    var n = HardwareDraft()
    n.devices = [DraftDevice(id: "dev1", uid: "es9", name: "ES-9")]
    n.addBase("es9", device: "dev1")
    n.modules.append(DraftModule(id: "es3", type: "es3", label: "ES-3", device: "dev1", outs: Array(1...8)))
    XCTAssertEqual(titles(n, "es3"), ["ADAT out of ES-9"], "only its current one (a hand-written file): an ES-9's optical ports are S/PDIF")
  }

  /// A standalone ES-8 on another ES-8's ADAT port (es8usermanual.html, standalone mode): that ES-8's ADAT bank each way,
  /// the upstream ES-8's USB connection untouched; it takes the port both ways.
  func testAStandaloneEs8OnAnotherEs8() {
    var d = HardwareDraft()
    d.devices = [DraftDevice(id: "dev1", uid: "es8-uid", name: "ES-8")]
    d.add("es8", device: "dev1")
    XCTAssertEqual(d.add("es8", device: "dev1"), "es8-2")
    let s = m(d, "es8-2")
    XCTAssertEqual(s.link, "adat")
    XCTAssertEqual(s.adatPort, "es8")
    XCTAssertEqual(s.outs, Array(9...16))
    XCTAssertEqual(s.ins, Array(5...8))
    XCTAssertEqual(m(d, "es8").link, "usb", "the upstream ES-8 stays on USB")
    XCTAssertEqual(d.connection("es8-2")?.title, "ADAT out of ES-8")
    XCTAssertEqual(HardwareText.channelCaptions(for: s, in: d), [HardwareText.es8StandaloneLine])
    XCTAssertNotNil(d.addBlocker("es3", device: "dev1"), "its ADAT out is taken")
    XCTAssertNotNil(d.addBlocker("es6", device: "dev1"), "its ADAT input is taken (a header is free, a lightpipe input is not)")
  }

  /// Changing Connected to records the new wiring and sets again what depends on it; what sits on a module follows it.
  func testChangingItRecordsAndReDefaults() {
    var d = rig()
    d.devices.append(DraftDevice(id: "dev2", uid: "cl-uid", name: "Clarett 8Pre"))
    d.setPair("es5", 2)
    d.connect("es5", to: "host:es8", detected: [])
    XCTAssertEqual(m(d, "es5").host, "es8")
    XCTAssertEqual(m(d, "es5").pair, 4, "the standard pair again")
    XCTAssertEqual(m(d, "esx8cv").host, "es5", "the expander follows its ES-5")
    d.connect("es3", to: "dev:dev2", detected: [])
    XCTAssertEqual(m(d, "es3").device, "dev2")
    XCTAssertNil(m(d, "es3").adatPort)
    XCTAssertEqual(m(d, "es3").outs, Array(1...8), "a free bank of the Clarett's outputs")
    XCTAssertTrue(d.guessed.contains("es3"))
    d.connect("es3", to: "port:es8", detected: [])
    XCTAssertEqual(m(d, "es3").device, "dev1")
    XCTAssertEqual(m(d, "es3").outs, Array(9...16))
    d.connect("es6", to: "host:es3", detected: [])
    XCTAssertEqual(m(d, "es6").host, "es3")
    XCTAssertEqual(m(d, "es6").adatPort, "es8", "the same interface: the lightpipe stays")
    d.connect("es8", to: "adat:cl-uid", detected: [es8Usb, clarett])
    XCTAssertEqual(m(d, "es8").link, "adat")
    XCTAssertNil(m(d, "es3").adatPort, "an ES-8 off USB lends no ADAT port: the ES-3 is on the interface's own")
    XCTAssertNil(m(d, "es6").adatPort)
    d.connect("es8", to: "usb", detected: [es8Usb, clarett])
    XCTAssertEqual(m(d, "es8").outs, Array(1...8))
  }

  /// An ES-6's lightpipe: an ES-8's ADAT input, or an ADAT input of its interface; positions 1–6 of a whole bank, the ES-7's
  /// 7 and 8 kept free; adding an ES-7 keeps its six inputs where they are.
  func testTheEs6sLightpipeAndItsBank() {
    var c = HardwareDraft()
    c.devices = [DraftDevice(id: "dev1", uid: "cl-uid", name: "Clarett 8Pre")]
    c.addBase("es3", device: "dev1")
    XCTAssertEqual(c.add("es6", device: "dev1"), "es6")
    XCTAssertEqual(c.connection("es6")?.title, "header of ES-3")
    XCTAssertEqual(c.lightpipe("es6"), HardwareDraft.Connection(id: "dev:dev1", title: "an ADAT input of Clarett 8Pre"))
    XCTAssertEqual(m(c, "es6").ins, Array(1...6))
    _ = c.addGeneric(device: "dev1", outs: 0, ins: 2, outVolts: nil, inVolts: 10, inDc: true)
    XCTAssertEqual(m(c, "generic").ins, [9, 10], "inputs 7 and 8 are the ES-6's ES-7 positions")
    c.setFirstChannel("es6", inputs: true, first: 11)
    c.setEs7("es6", true)
    XCTAssertEqual(m(c, "es6").ins, Array(11...18), "its six inputs stay; the ES-7's follow them")
    c.setEs7("es6", false)
    XCTAssertEqual(m(c, "es6").ins, Array(11...16))
    // A plain ES-8 has one ADAT input: a second ES-6 (on the ES-3's free header) has nowhere for its lightpipe.
    var e = HardwareDraft()
    e.devices = [DraftDevice(id: "dev1", uid: "es8-uid", name: "ES-8")]
    e.add("es8", device: "dev1")
    e.add("es3", device: "dev1")
    XCTAssertEqual(e.add("es6", device: "dev1"), "es6")
    XCTAssertEqual(e.addBlocker("es6", device: "dev1"), "Its lightpipe needs an ADAT input: the ES-8's already takes ES-6.")
  }

  /// Removing a module removes what its wiring hangs on it (an ES-6 with its header's module, an ES-3 or ES-6 with the
  /// ES-8 whose ADAT port it uses), after the confirmation, which says what could move first.
  func testRemovalFollowsTheWiring() {
    var d = rig()
    XCTAssertEqual(d.removal("es8"), ["es8", "es3", "es5", "es6", "esx8cv"])
    XCTAssertEqual(d.removal("es3"), ["es3", "es5", "esx8cv"])
    XCTAssertEqual(d.movableOnRemoval("es3").map(\.id), ["es5"], "the ES-8 has no ES-5: the ES-5 can move there")
    d.devices.append(DraftDevice(id: "dev2", uid: "cl-uid", name: "Clarett 8Pre"))
    d.addBase("es3", device: "dev2")
    XCTAssertEqual(d.movableOnRemoval("es8").map(\.id), ["es3", "es5", "es6"],
                   "the ES-3 to the Clarett's ADAT out, the ES-5 and the ES-6 to the second ES-3's headers")
    d.remove("es8")
    XCTAssertEqual(d.modules.map(\.id), ["es3-2"])
  }

  /// A wiring the engine's migration chose among several asks to be confirmed until it is, or until Connected to changes.
  func testWiringToConfirm() {
    var d = HardwareDraft.decode(#"{"devices":[{"id":"dev1","uid":"u","name":"Studio Aggregate"}],"modules":[{"id":"es8","type":"es8","label":"ES-8","device":"dev1","link":"usb","outs":[1,2,3,4,5,6,7,8],"ins":[1,2,3,4]},{"id":"es3","type":"es3","label":"ES-3","device":"dev1","outs":[9,10,11,12,13,14,15,16],"adatPort":"es8","wiringToConfirm":true}]}"#)
    XCTAssertEqual(m(d, "es3").wiringToConfirm, true)
    d.confirmWiring("es3")
    XCTAssertNil(m(d, "es3").wiringToConfirm)
    XCTAssertFalse(d.json().contains("wiringToConfirm"))
    XCTAssertTrue(d.json().contains(#""adatPort":"es8""#))
    d.modules[1].wiringToConfirm = true
    d.connect("es3", to: "dev:dev1", detected: [])
    XCTAssertNil(m(d, "es3").wiringToConfirm)
  }

  /// Review round 2: a guess of channels is part of the setup (`channelsToCheck`): it survives the JSON the plug-in
  /// applies and reads back, until the channels are changed or checked.
  func testAGuessSurvivesApply() {
    var d = rig()
    XCTAssertTrue(d.json().contains(#""channelsToCheck":true"#))
    let applied = HardwareDraft.decode(d.json())
    XCTAssertTrue(applied.guessed.contains("es3"), "after Apply the Edit form still asks to check them")
    d.setFirstChannel("es3", inputs: false, first: 11)
    XCTAssertFalse(HardwareDraft.decode(d.json()).guessed.contains("es3"))
    d.guessed.remove("es6")   // Channels checked
    XCTAssertNil(m(d, "es6").channelsToCheck)
  }

  /// Review round 2: one rewire step moves what depends on a module with it. An ES-3 moved to another interface takes the
  /// ES-6 on its header along (a lightpipe and a bank there, to confirm); an ES-6 moved to a header on another interface
  /// gets a new bank there even when its new lightpipe choice looks the same.
  func testRewireMovesDependants() {
    var d = HardwareDraft()
    d.devices = [DraftDevice(id: "dev1", uid: "agg", name: "Studio Aggregate"), DraftDevice(id: "dev2", uid: "cl-uid", name: "Clarett 8Pre")]
    d.addBase("es3", device: "dev1")
    XCTAssertEqual(d.add("es6", device: "dev1"), "es6")
    d.setFirstChannel("es6", inputs: true, first: 11)
    _ = d.addGeneric(device: "dev2", outs: 0, ins: 2, outVolts: nil, inVolts: 10, inDc: true)
    d.connect("es3", to: "dev:dev2", detected: [])
    XCTAssertEqual(m(d, "es3").device, "dev2")
    XCTAssertEqual(m(d, "es6").device, "dev2", "the ES-6 goes with the module whose header it is on")
    XCTAssertEqual(d.lightpipe("es6")?.id, "dev:dev2")
    XCTAssertEqual(m(d, "es6").ins, Array(3...8), "a new bank on the Clarett, after the interface's inputs 1–2")
    XCTAssertEqual(m(d, "es6").wiringToConfirm, true)
    XCTAssertTrue(d.guessed.contains("es6"))
    var e = HardwareDraft()
    e.devices = d.devices
    e.addBase("es3", device: "dev1")
    e.add("es6", device: "dev1")
    e.setFirstChannel("es6", inputs: true, first: 11)
    e.addBase("es3", device: "dev2")
    _ = e.addGeneric(device: "dev2", outs: 0, ins: 2, outVolts: nil, inVolts: 10, inDc: true)
    e.connect("es6", to: "host:es3-2", detected: [])
    XCTAssertEqual(m(e, "es6").device, "dev2")
    XCTAssertEqual(m(e, "es6").ins, Array(3...8), "a device change always allocates a new bank")
  }

  /// Review round 2: an ES-8 leaving USB, by either path, lends no ADAT port any more: what used it moves to another free
  /// port on its interface (to confirm), or goes when none is left.
  func testLeavingUsbMovesOrRemovesWhatUsedItsPort() {
    var d = rig()
    d.connect("es8", to: "adat:cl-uid", detected: [es8Usb, clarett])
    XCTAssertEqual(m(d, "es8").link, "adat")
    XCTAssertNil(m(d, "es3").adatPort, "the ES-3 on the Clarett's own ADAT out")
    XCTAssertEqual(m(d, "es3").wiringToConfirm, true)
    XCTAssertNil(m(d, "es6").adatPort)
    XCTAssertEqual(m(d, "es6").wiringToConfirm, true)
    var e = HardwareDraft()
    e.devices = [DraftDevice(id: "dev1", uid: "es8-uid", name: "ES-8")]
    e.add("es8", device: "dev1")
    e.modules.append(DraftModule(id: "es8-2", type: "es8", label: "ES-8 2", device: "dev1", link: "usb", outs: Array(17...24), ins: Array(13...16)))
    e.add("es3", device: "dev1")
    XCTAssertEqual(m(e, "es3").adatPort, "es8")
    e.connect("es8", to: "port:es8-2", detected: [])
    XCTAssertEqual(m(e, "es8").adatPort, "es8-2")
    XCTAssertFalse(e.modules.contains { $0.id == "es3" }, "no ADAT out left for it on an ES-8 record: it goes")
  }

  /// Review round 2: a refused file's ES-6 hosted on itself, or two hosting each other, stays on the page.
  func testBrokenHeadersStayOnThePage() {
    var d = HardwareDraft()
    d.devices = [DraftDevice(id: "dev1", uid: "es8-uid", name: "ES-8")]
    d.addBase("es8", device: "dev1")
    d.modules += [DraftModule(id: "es6", type: "es6", label: "ES-6", device: "dev1", ins: Array(5...10), host: "es6"),
                  DraftModule(id: "es6-2", type: "es6", label: "ES-6 2", device: "dev1", ins: Array(13...18), host: "es6-3"),
                  DraftModule(id: "es6-3", type: "es6", label: "ES-6 3", device: "dev1", ins: Array(19...24), host: "es6-2")]
    XCTAssertEqual(d.tree(device: "dev1").map(\.module.id), ["es8", "es6", "es6-2", "es6-3"])
  }

  /// Addition D (the engine's rule after review 1c): an interface's own ADAT ports are never counted (it may have several),
  /// so nothing on an interface is greyed or refused because another module uses its ports; an ES-8's port is always
  /// recorded by the ES-8's id, also on a record that is that ES-8.
  func testInterfacePortsAreNotCountedEs8PortsAreNamed() {
    var c = HardwareDraft()
    c.devices = [DraftDevice(id: "dev1", uid: "cl-uid", name: "Clarett 8Pre")]
    c.addBase("es3", device: "dev1")
    c.addBase("es3", device: "dev1")
    XCTAssertEqual(c.add("es6", device: "dev1"), "es6")
    XCTAssertNil(c.addBlocker("es6", device: "dev1"), "another ES-6 on the Clarett's ADAT ports is not refused")
    XCTAssertEqual(c.add("es6", device: "dev1"), "es6-2")
    XCTAssertNil(m(c, "es6").adatPort)
    XCTAssertNil(m(c, "es6-2").adatPort)
    XCTAssertNil(c.addBlocker("es8", device: "dev1"), "a standalone ES-8 on the Clarett's ADAT ports too")
    XCTAssertEqual(c.lightpipeChoices("es6-2").map(\.title), ["an ADAT input of Clarett 8Pre"])
    var e = HardwareDraft()
    e.devices = [DraftDevice(id: "dev1", uid: "es8-uid", name: "ES-8")]
    e.add("es8", device: "dev1")
    e.add("es3", device: "dev1")
    e.add("es6", device: "dev1")
    XCTAssertEqual(m(e, "es3").adatPort, "es8", "named, never absent, on the ES-8's own record")
    XCTAssertEqual(m(e, "es6").adatPort, "es8")
  }

  /// Review h3: only a record named exactly "ES-8", "ES-9" or "NTX-8CV" is that device itself; any other name may be an
  /// aggregate and is offered every connection the engine allows, with the line that RackBridge cannot see its ports.
  func testAnAggregateNameIsOfferedEveryConnection() {
    var a = HardwareDraft()
    a.devices = [DraftDevice(id: "dev1", uid: "agg", name: "ES-8 + Clarett")]
    XCTAssertEqual(a.add("es8", device: "dev1"), "es8")
    XCTAssertEqual(m(a, "es8").link, "usb", "a name with ES-8 in it: most likely its USB ES-8")
    XCTAssertEqual(a.connection("es8")?.title, "USB, inside ES-8 + Clarett")
    XCTAssertTrue(titles(a, "es8").contains("ADAT out of ES-8 + Clarett"), "standalone on the aggregate's own ADAT port")
    XCTAssertEqual(a.add("es3", device: "dev1"), "es3")
    XCTAssertEqual(titles(a, "es3"), ["ADAT out of ES-8", "ADAT out of ES-8 + Clarett"], "the Clarett's ADAT ports offered")
    XCTAssertNil(a.addBlocker("es3", device: "dev1"), "a second ES-3 on the Clarett's ADAT ports")
    a.connect("es3", to: "dev:dev1", detected: [])
    XCTAssertNil(m(a, "es3").adatPort)
    XCTAssertTrue(HardwareText.connectionCaptions(for: m(a, "es3"), in: a).contains(HardwareText.adatUnknown("ES-8 + Clarett")))
    XCTAssertNil(a.addBlocker("generic", device: "dev1"), "its own jacks: the Clarett's")
    var b = HardwareDraft()
    b.devices = [DraftDevice(id: "dev1", uid: "agg2", name: "ES-8 + ES-9")]
    b.add("es8", device: "dev1")
    XCTAssertNil(b.addBlocker("es9", device: "dev1"), "an aggregate holding an ES-8 and an ES-9")
    XCTAssertEqual(b.add("es9", device: "dev1"), "es9")
    XCTAssertEqual(b.connection("es9")?.title, "USB, inside ES-8 + ES-9")
    var e = HardwareDraft()
    e.devices = [DraftDevice(id: "dev1", uid: "es9", name: "ES-9")]
    e.add("es9", device: "dev1")
    XCTAssertEqual(e.addBlocker("es3", device: "dev1"), "ES-9's optical ports are S/PDIF, not ADAT.", "exactly an ES-9: itself")
    XCTAssertEqual(e.addBlocker("es8", device: "dev1"), "ES-9's optical ports are S/PDIF, not ADAT.")
  }

  /// Review h4: another detected interface whose name merely contains "ES-8" may be an aggregate with ADAT ports: an
  /// ES-8 can go standalone on it, as on any interface not named exactly after one Expert Sleepers device.
  func testAnotherDetectedAggregateIsAnAdatSource() {
    var d = HardwareDraft()
    d.devices = [DraftDevice(id: "dev1", uid: "es8-uid", name: "ES-8")]
    d.addBase("es8", device: "dev1")
    let agg = DetectedDevice(uid: "agg-uid", name: "ES-8 + Clarett", outputs: 42, inputs: 32)
    let es9 = DetectedDevice(uid: "es9-uid", name: "ES-9", outputs: 16, inputs: 14)
    let t = titles(d, "es8", [es8Usb, agg, es9])
    XCTAssertTrue(t.contains("ADAT out of ES-8 + Clarett"), "\(t)")
    XCTAssertFalse(t.contains("ADAT out of ES-9"), "exactly an ES-9: no ADAT")
    d.connect("es8", to: "adat:agg-uid", detected: [es8Usb, agg, es9])
    XCTAssertEqual(m(d, "es8").link, "adat")
    XCTAssertEqual(d.devices[0].name, "ES-8 + Clarett")
    XCTAssertNil(d.impossibleWiring("es8"))
  }

  /// Addition A: a move never invents a port. An ES-6 moved onto the header of an ES-3 on a plain ES-8 record whose one
  /// ADAT input another ES-6 takes (directly, or carried by its ES-3's move) has nowhere for its lightpipe: the change is
  /// refused whole, the draft unchanged, with the plug-in check's reason; on an interface that may have ADAT ports of its
  /// own (not counted) it goes there.
  func testAMoveNeverInventsAPort() {
    let taken = "ES-8's ADAT input already takes ES-6: ES-6 2's lightpipe has nowhere to go there."
    // Directly: ES-6 2 (on a Clarett's ES-3) to the header of the ES-8 record's ES-3.
    var d = HardwareDraft()
    d.devices = [DraftDevice(id: "dev1", uid: "es8-uid", name: "ES-8"), DraftDevice(id: "dev2", uid: "cl-uid", name: "Clarett 8Pre")]
    d.addBase("es8", device: "dev1")
    d.addBase("es3", device: "dev1")
    d.addBase("es6", device: "dev1")
    d.addBase("es3", device: "dev2")
    d.addBase("es6", device: "dev2")
    XCTAssertEqual(m(d, "es6").adatPort, "es8")
    XCTAssertEqual(m(d, "es6-2").host, "es3-2")
    XCTAssertTrue(titles(d, "es6-2").contains("header of ES-3"), "its header is free: offered")
    let before = d
    XCTAssertEqual(d.connectRefusal("es6-2", to: "host:es3", detected: []), taken)
    XCTAssertEqual(d.connect("es6-2", to: "host:es3", detected: []), taken)
    XCTAssertEqual(d, before, "refused whole: nothing changed")
    XCTAssertEqual(d.connectFromMenu("es6-2", to: "host:es3", detected: []), taken)
    XCTAssertEqual(d, before)
    // Carried by its host: the Clarett's ES-3 (ES-6 2 on its header) to the ADAT out of the ES-8 (free once the first
    // ES-3 is gone): ES-6 2 would follow it onto the ES-8 record.
    var c = before
    c.remove("es3")
    let carried = c
    XCTAssertTrue(titles(c, "es3-2").contains("ADAT out of ES-8"))
    XCTAssertEqual(c.connect("es3-2", to: "port:es8", detected: []), taken)
    XCTAssertEqual(c, carried, "the ES-3 stays where it was, and its ES-6")
    // The ES-8's ADAT input free: both moves are made, the lightpipe on it.
    var free = carried
    free.remove("es6")
    XCTAssertNil(free.connect("es3-2", to: "port:es8", detected: []))
    XCTAssertEqual(m(free, "es6-2").device, "dev1")
    XCTAssertEqual(m(free, "es6-2").adatPort, "es8")
    XCTAssertEqual(m(free, "es6-2").wiringToConfirm, true)
    // Review h3: the header gives only the clock: on the header of an ES-8 whose input is taken, the lightpipe goes to an
    // ADAT input of an interface that may have one (an aggregate, not counted).
    var agg = HardwareDraft()
    agg.devices = [DraftDevice(id: "dev1", uid: "agg", name: "Studio Aggregate"), DraftDevice(id: "dev2", uid: "cl-uid", name: "Clarett 8Pre")]
    agg.addBase("es8", device: "dev1", link: "usb")
    agg.addBase("es3", device: "dev1")
    agg.addBase("es6", device: "dev1")
    agg.connect("es6", to: "host:es3", detected: [])
    XCTAssertEqual(m(agg, "es6").adatPort, "es8")
    agg.addBase("es3", device: "dev1")
    agg.addBase("es3", device: "dev2")
    agg.addBase("es6", device: "dev2")
    XCTAssertEqual(m(agg, "es6-2").host, "es3-3")
    var viaEs8 = agg
    XCTAssertNil(viaEs8.connect("es6-2", to: "host:es8", detected: []), "the ES-8's header, the aggregate's own ADAT input")
    XCTAssertEqual(m(viaEs8, "es6-2").host, "es8")
    XCTAssertNil(m(viaEs8, "es6-2").adatPort)
    XCTAssertEqual(m(viaEs8, "es6-2").device, "dev1")
    XCTAssertNil(agg.connect("es6-2", to: "host:es3-2", detected: []), "an ES-3's header: the aggregate's own ADAT input (not counted)")
    XCTAssertNil(m(agg, "es6-2").adatPort)
    XCTAssertEqual(m(agg, "es6-2").device, "dev1")
  }

  /// Review round 2: the removal's advice names every field that keeps a module (tried on a copy).
  func testRemovalAdviceNamesTheFields() {
    var d = HardwareDraft()
    d.devices = [DraftDevice(id: "dev1", uid: "agg", name: "Studio Aggregate")]
    d.addBase("es8", device: "dev1")
    d.modules.append(DraftModule(id: "es3", type: "es3", label: "ES-3", device: "dev1", outs: Array(1...8) .map { $0 + 30 }))
    d.modules.append(DraftModule(id: "es6", type: "es6", label: "ES-6", device: "dev1", ins: Array(5...10), host: "es3", adatPort: "es8"))
    XCTAssertEqual(HardwareDraft.removalMoveLine(d.keepableOnRemoval("es8")), "To keep ES-6, change its Lightpipe to first (in its Edit form).")
    d.modules[2].host = "es8"
    XCTAssertEqual(HardwareDraft.removalMoveLine(d.keepableOnRemoval("es8")),
                   "To keep ES-6, change its Connected to and Lightpipe to first (in its Edit form).")
  }

  /// A choice the setup does not offer changes nothing; the same choice again changes nothing.
  func testAChoiceNotOfferedChangesNothing() {
    var d = rig()
    let before = d
    d.connect("es3", to: "dev:dev1", detected: [])
    d.connect("es3", to: "dev:dev9", detected: [])
    d.connect("es5", to: "host:es6", detected: [])
    d.connect("esx8cv", to: "host:es3", detected: [])
    d.connect("es8", to: "adat:nowhere", detected: [es8Usb])
    d.connect("es3", to: "port:es8", detected: [])
    d.connect("es6", to: "host:es8", detected: [])
    d.connect("es5", to: "nonsense", detected: [])
    XCTAssertEqual(d, before)
  }

  /// The fields' names and the lines.
  func testTheTexts() {
    XCTAssertEqual(HardwareTitle.connectedTo, "Connected to")
    XCTAssertEqual(HardwareTitle.lightpipeTo, "Lightpipe to")
    XCTAssertEqual(HardwareText.usbOwn, "USB (its own audio device)")
    XCTAssertEqual(HardwareText.adatUnknown("Clarett 8Pre"),
                   "RackBridge cannot see whether Clarett 8Pre has an ADAT port: keep this only if it has one.")
    XCTAssertEqual(HardwareText.wiredSo, "It is wired so")
    XCTAssertEqual(HardwareText.channelsChecked, "Channels checked")
  }
}
