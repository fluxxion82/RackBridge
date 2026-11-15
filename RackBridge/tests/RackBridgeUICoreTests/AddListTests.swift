import XCTest
@testable import RackBridgeUICore

/// Phase H: Add a module is one flat list of every module RackBridge knows, in one order; an entry is enabled only when
/// the setup has somewhere to connect it (a free header, a free ADAT port of an ES-8 on USB, an interface that may have
/// an ADAT port), else it says why. Adding records the most likely wiring and returns the module whose form opens.
final class AddListTests: XCTestCase {
  private func interface(_ name: String) -> HardwareDraft {
    var d = HardwareDraft()
    d.devices = [DraftDevice(id: "dev1", uid: "u", name: name)]
    return d
  }

  private func enabled(_ d: HardwareDraft) -> [String] { d.addChoices(device: "dev1").filter { $0.why == nil }.map(\.type) }
  private func why(_ d: HardwareDraft, _ type: String) -> String? { d.addChoices(device: "dev1").first { $0.type == type }?.why }
  private func m(_ d: HardwareDraft, _ id: String) -> DraftModule { d.modules.first { $0.id == id }! }

  /// Every module in one order, whatever the setup; the titles as the menu shows them.
  func testOneFlatListInOneOrder() {
    let empty = interface("Clarett 8Pre")
    XCTAssertEqual(empty.addChoices(device: "dev1").map(\.type),
                   ["es8", "es9", "es3", "es5", "es6", "es7", "esx8gt", "esx8cv", "ntx8cv", "generic"])
    XCTAssertEqual(empty.addChoices(device: "dev1").map(\.title),
                   ["ES-8", "ES-9", "ES-3", "ES-5", "ES-6", "ES-7 (into an ES-6)", "ESX-8GT", "ESX-8CV", "NTX-8CV",
                    "Its own jacks (DC-coupled)…"])
  }

  /// A first interface (not Expert Sleepers): what can go on an ADAT port or its own jacks is enabled; what needs a host
  /// says which host to add first.
  func testAnEmptyInterfaceOffersWhatNeedsNoHost() {
    let d = interface("Clarett 8Pre")
    XCTAssertEqual(enabled(d), ["es8", "es9", "es3", "ntx8cv", "generic"])
    XCTAssertEqual(why(d, "es5"), "An ES-5 connects to the header of an ES-8, ES-3 or ES-9: add one of those first.")
    XCTAssertEqual(why(d, "es6"), "An ES-6 connects to the header of an ES-8 or ES-3 on this interface: add one of those first.")
    XCTAssertEqual(why(d, "es7"), "An ES-7 plugs into an ES-6: add the ES-6 first.")
    XCTAssertEqual(why(d, "esx8gt"), "An ESX-8GT plugs into a header of an ES-5: add the ES-5 first.")
  }

  /// An ES-8 on USB: its ADAT out takes one ES-3 (or a standalone ES-8), its ADAT input one ES-6; its jacks are its
  /// module's; each added module records the port it took.
  func testAnEs8OnUsb() {
    var d = interface("ES-8")
    XCTAssertEqual(enabled(d), ["es8"], "an ES-3 sits on the ES-8's ADAT out: the ES-8 comes first")
    XCTAssertEqual(why(d, "es3"), "Add the ES-8 first: an ES-3 sits on its ADAT out.")
    XCTAssertEqual(why(d, "es9"), "An ES-9 is a USB audio device of its own: choose it with Change….")
    XCTAssertEqual(why(d, "generic"), "ES-8's jacks are its module's: add the module instead.")
    XCTAssertEqual(d.add("es8", device: "dev1"), "es8")
    XCTAssertEqual(m(d, "es8").link, "usb")
    XCTAssertEqual(enabled(d), ["es8", "es3", "es5", "es6"], "a second ES-8 would be standalone on its ADAT port")
    XCTAssertEqual(d.add("es3", device: "dev1"), "es3")
    XCTAssertEqual(m(d, "es3").adatPort, "es8")
    XCTAssertEqual(why(d, "es3"), "The ES-8's ADAT out carries eight channels, and ES-3 uses them.")
    XCTAssertEqual(why(d, "es8"), "The ES-8's ADAT out or input is taken: a standalone ES-8 on it needs both.")
    XCTAssertEqual(d.add("es5", device: "dev1"), "es5")
    XCTAssertEqual(m(d, "es5").host, "es8", "the first host in the setup's order")
    XCTAssertEqual(d.add("es5", device: "dev1"), "es5-2")
    XCTAssertEqual(m(d, "es5-2").host, "es3")
    XCTAssertEqual(why(d, "es5"), "Every ES-8, ES-3 and ES-9 here already has an ES-5.")
    XCTAssertEqual(d.add("es6", device: "dev1"), "es6")
    XCTAssertEqual(m(d, "es6").host, "es8")
    XCTAssertEqual(m(d, "es6").adatPort, "es8")
    XCTAssertEqual(m(d, "es6").ins, Array(5...10), "the ES-8's ADAT input bank")
    XCTAssertEqual(why(d, "es6"), "Its lightpipe needs an ADAT input: the ES-8's already takes ES-6.")
    XCTAssertEqual(d.add("es7", device: "dev1"), "es6", "an ES-7 is fitted on the first ES-6 without one: its form opens")
    XCTAssertEqual(m(d, "es6").ins, Array(5...12), "its six inputs stay; the ES-7's are positions 7 and 8")
    XCTAssertEqual(why(d, "es7"), "Every ES-6 here already has an ES-7.")
    XCTAssertEqual(d.add("esx8cv", device: "dev1"), "esx8cv")
    XCTAssertEqual(m(d, "esx8cv").host, "es5")
    XCTAssertEqual(m(d, "esx8cv").header, 2)
    for _ in 0..<9 { d.add("esx8gt", device: "dev1") }
    XCTAssertEqual(why(d, "esx8gt"), "Every ES-5 header is taken.")
    XCTAssertNil(d.add("esx8gt", device: "dev1"), "a disabled entry adds nothing")
    XCTAssertNil(d.add("generic", device: "dev1"), "the generic form adds its own module")
  }

  /// An ES-9 and an NTX-8CV: each once per interface, never on another module's USB device; nothing ADAT on an ES-9
  /// (its optical ports are S/PDIF).
  func testUsbModulesAndTheEs9() {
    var d = interface("ES-9")
    XCTAssertEqual(enabled(d), ["es9"])
    XCTAssertEqual(why(d, "es3"), "ES-9's optical ports are S/PDIF, not ADAT.")
    XCTAssertEqual(why(d, "es8"), "ES-9's optical ports are S/PDIF, not ADAT.")
    XCTAssertEqual(why(d, "ntx8cv"), "An NTX-8CV is a USB audio device of its own: choose it with Change….")
    d.add("es9", device: "dev1")
    XCTAssertEqual(why(d, "es9"), "ES-9 already has its ES-9.")
    XCTAssertEqual(enabled(d), ["es5"])
  }
}
