import XCTest
@testable import RackBridgeUICore

/// Hardware page 0.2.1 (step 3): each module's one plain line, what it gives and what it is connected to, from its type,
/// host, link and channels; the channels only where they say something (behind an interface, or not the module's own).
final class ModuleLineTests: XCTestCase {
  func line(_ id: String, _ d: HardwareDraft) -> String { HardwareDraft.moduleLine(d.modules.first { $0.id == id }!, in: d) }

  /// Topology A: the ES-8 on USB, the ES-3 on its ADAT out, the ES-5 on its outs 7/8.
  func usb() -> HardwareDraft {
    var d = HardwareDraft()
    d.devices = [DraftDevice(id: "dev1", uid: "es8-uid", name: "ES-8")]
    d.addBase("es8", device: "dev1")
    d.addBase("es3", device: "dev1")
    d.addExpander("es5", host: "es8")
    return d
  }

  /// The migrated studio: the ES-8 behind the Clarett's ADAT (its channels 11–18 / 13–16 as v0.1 saved them), its ES-5.
  func clarett() -> HardwareDraft {
    var d = HardwareDraft()
    d.devices = [DraftDevice(id: "dev1", uid: "cl-uid", name: "Clarett 8Pre")]
    d.addBase("es8", device: "dev1", link: "adat")
    d.setFirstChannel("es8", inputs: false, first: 11)
    d.setFirstChannel("es8", inputs: true, first: 13)
    d.addExpander("es5", host: "es8")
    return d
  }

  func testEs8OnUsbAndBehindAnInterface() {
    var d = usb()
    XCTAssertEqual(line("es8", d), "8 outputs, 4 inputs · USB")
    d.setFirstChannel("es8", inputs: false, first: 3)
    XCTAssertEqual(line("es8", d), "8 outputs, 4 inputs · USB, channels 3–10 / 1–4", "custom channels are shown")
    let c = clarett()
    XCTAssertEqual(line("es8", c), "8 outputs, 4 inputs · ADAT, channels 11–18 / 13–16")
  }

  /// Phase G: an ES-3's line states its channels, never a guess at its cabling (it was "ES-8's ADAT out").
  func testEs3ShowsItsChannels() {
    var d = usb()
    XCTAssertEqual(line("es3", d), "8 outputs · channels 9–16")
    d.setFirstChannel("es3", inputs: false, first: 17)
    XCTAssertEqual(line("es3", d), "8 outputs · channels 17–24")
    var c = clarett()
    c.addBase("es3", device: "dev1")
    XCTAssertEqual(line("es3", c), "8 outputs · channels 1–8", "behind an interface: its channels")
  }

  func testEs5UsesOneOutputOfItsHostOrTwoWithAHeaderFourToSix() {
    var d = usb()
    XCTAssertEqual(line("es5", d), "8 gates · on ES-8 (uses its output 7)")
    d.addExpander("esx8gt", host: "es5", header: 2)
    XCTAssertEqual(line("es5", d), "8 gates · on ES-8 (uses its output 7)", "headers 2 and 3 ride on the left channel")
    d.addExpander("esx8cv", host: "es5", header: 4)
    XCTAssertEqual(line("es5", d), "8 gates · on ES-8 (uses its outputs 7 and 8)", "a header 4–6 needs the right one too")
    d.setPair("es5", 2)
    XCTAssertEqual(line("es5", d), "8 gates · on ES-8 (uses its outputs 3 and 4)", "the text follows the pair")
    d.setLabel("es8", "Rack A")
    XCTAssertEqual(line("es5", d), "8 gates · on Rack A (uses its outputs 3 and 4)", "the host by its label")
    var e = usb()
    e.remove("es5")
    e.addExpander("es5", host: "es3")
    XCTAssertEqual(line("es5", e), "8 gates · on ES-3 (uses its output 7)")
  }

  func testEs5OnAnEs9UsesItsChannels() {
    var d = HardwareDraft()
    d.devices = [DraftDevice(id: "dev1", uid: "es9-uid", name: "ES-9")]
    d.addBase("es9", device: "dev1")
    d.addExpander("es5", host: "es9")
    XCTAssertEqual(line("es9", d), "8 outputs, 14 inputs · USB")
    XCTAssertEqual(line("es5", d), "8 gates · on ES-9 (uses its channel 7)")
    d.addExpander("esx8gt", host: "es5", header: 5)
    XCTAssertEqual(line("es5", d), "8 gates · on ES-9 (uses its channels 7 and 8)")
    XCTAssertEqual(line("esx8gt", d), "8 gates · on ES-5, header 5")
  }

  func testExpandersAndTheOtherTypes() {
    var d = usb()
    d.addExpander("esx8gt", host: "es5", header: 2)
    d.addExpander("esx8cv", host: "es5", header: 3)
    XCTAssertEqual(line("esx8gt", d), "8 gates · on ES-5, header 2")
    XCTAssertEqual(line("esx8cv", d), "8 CV outputs · on ES-5, header 3")
    d.addBase("es6", device: "dev1")
    XCTAssertEqual(line("es6", d), "6 inputs · channels 5–10")
    d.setEs7("es6", true)
    XCTAssertEqual(line("es6", d), "8 inputs · channels 5–12")
    var n = HardwareDraft()
    n.devices = [DraftDevice(id: "dev1", uid: "ntx", name: "NTX-8CV")]
    n.addBase("ntx8cv", device: "dev1")
    XCTAssertEqual(line("ntx8cv", n), "8 outputs · USB")
    n.setFirstChannel("ntx8cv", inputs: false, first: 2)
    XCTAssertEqual(line("ntx8cv", n), "8 outputs · USB, channels 2–9")
    var g = HardwareDraft()
    g.devices = [DraftDevice(id: "dev1", uid: "m", name: "MOTU")]
    let id = g.addGeneric(device: "dev1", outs: 2, ins: 1, outVolts: 10, inVolts: 10)!
    XCTAssertEqual(line(id, g), "2 outputs, 1 input · channels 1–2 / 1")
    g.setGeneric(id, outs: 1, ins: 0, outFirst: 3, inFirst: nil, outVolts: 10, inVolts: nil, inDc: false)
    XCTAssertEqual(line(id, g), "1 output · channels 3")
    g.setGeneric(id, outs: 0, ins: 0, outFirst: nil, inFirst: nil, outVolts: nil, inVolts: nil, inDc: false)
    XCTAssertEqual(line(id, g), "no jacks")
  }

  /// The module's ordinary channels: what the draft itself gives it on its interface and link (on Add, on a change of
  /// "Connected by"), with the module left out of the occupied channels.
  func testOrdinaryChannelsLeaveTheModuleOut() {
    let d = usb()
    XCTAssertEqual(d.ordinaryChannels("es8")?.outs, Array(1...8))
    XCTAssertEqual(d.ordinaryChannels("es8")?.ins, Array(1...4))
    XCTAssertEqual(d.ordinaryChannels("es3")?.outs, Array(9...16), "the ES-8 holds 1–8; the ES-3's own 9–16 do not count")
    XCTAssertNil(d.ordinaryChannels("es5"), "hosted: no channels of its own")
    XCTAssertNil(clarett().ordinaryChannels("es8"), "Phase G: over ADAT the channels are the interface's own")
  }

  /// Review of 0.2.1, finding 2: a next-free map that is not one contiguous run is never ordinary (an aggregate with two
  /// channels ahead of the ES-8).
  func testASplitRunIsNeverOrdinary() {
    var d = HardwareDraft()
    d.devices = [DraftDevice(id: "dev1", uid: "agg", name: "RB Aggregate")]
    d.addBase("es8", device: "dev1", link: "usb")   // an ES-8 inside the aggregate, over USB
    d.setFirstChannel("es8", inputs: false, first: 3)
    d.addBase("es3", device: "dev1")
    XCTAssertEqual(d.modules[1].outs, Array(11...18), "Phase H: on the ES-8's ADAT bank, after its own outputs 3–10")
    d.modules[1].outs = [1, 2, 11, 12, 13, 14, 15, 16]   // a hand-made map split around the ES-8
    XCTAssertEqual(line("es3", d), "8 outputs · channels 1–2, 11–16")
    XCTAssertEqual(d.customChannels(), ["es8", "es3"], "a split run is never ordinary")
    // The ES-8 behind an interface: its ADAT out is not 9–16 of that interface.
    var c = HardwareDraft()
    c.devices = [DraftDevice(id: "dev1", uid: "cl", name: "MOTU")]
    c.addBase("es8", device: "dev1", link: "adat")
    c.addBase("es3", device: "dev1")
    XCTAssertEqual(line("es3", c), "8 outputs · channels 9–16")
  }
}
