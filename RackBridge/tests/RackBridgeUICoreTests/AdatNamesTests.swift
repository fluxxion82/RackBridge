import XCTest
@testable import RackBridgeUICore

/// Phase H, Task 5 (optional): the channel names CoreAudio reports for each detected device reach the editor (the
/// snapshot's `devices[].outputNames` / `inputNames`, each name at its channel's position), and a module on its
/// interface's own ADAT port takes the first whole bank of eight channels the interface names ADAT, each jack at its
/// position, with a line saying where they came from. Only a module just added, or whose connection just changed, takes
/// them: re-choosing the same connection or fitting an ES-7 keeps the channels. A driver that names no complete bank ADAT
/// changes nothing.
final class AdatNamesTests: XCTestCase {
  /// Ten analogue outputs, eight ADAT outputs (11–18) and S/PDIF; eight inputs and eight ADAT inputs (9–16).
  private let named = DetectedDevice(uid: "si", name: "Studio Interface", outputs: 20, inputs: 16,
                                     outputNames: (1...10).map { "Analogue \($0)" } + (1...8).map { "ADAT \($0)" } + ["S/PDIF L", "S/PDIF R"],
                                     inputNames: (1...8).map { "Mic/Line \($0)" } + (1...8).map { "ADAT In \($0)" })

  private func draft() -> HardwareDraft {
    var d = HardwareDraft()
    d.devices = [DraftDevice(id: "dev1", uid: "si", name: "Studio Interface")]
    return d
  }

  private func m(_ d: HardwareDraft, _ id: String) -> DraftModule { d.modules.first { $0.id == id }! }

  func testChannelsAndBanksNamedAdat() {
    XCTAssertEqual(HardwareDraft.adatLabel("ADAT 3")?.prefix, "adat")
    XCTAssertEqual(HardwareDraft.adatLabel("ADAT Out 12")?.number, 12)
    XCTAssertNil(HardwareDraft.adatLabel("Out 9"))
    XCTAssertNil(HardwareDraft.adatLabel("ADAT L"))
    XCTAssertEqual(draft().namedAdatBanks(device: "dev1", inputs: false, detected: [named]), [Array(11...18)])
    let six = DetectedDevice(uid: "si", name: "Studio Interface", outputs: 16, inputs: 0,
                             outputNames: (1...10).map { "Out \($0)" } + (1...6).map { "ADAT \($0)" })
    XCTAssertEqual(draft().namedAdatBanks(device: "dev1", inputs: false, detected: [six]), [], "six named channels are no bank")
    // Review round 2: the last four channels of one port and a whole second port: only the second port is a bank.
    let split = DetectedDevice(uid: "si", name: "Studio Interface", outputs: 12, inputs: 0,
                               outputNames: (5...8).map { "ADAT A \($0)" } + (1...8).map { "ADAT B \($0)" })
    XCTAssertEqual(draft().namedAdatBanks(device: "dev1", inputs: false, detected: [split]), [Array(5...12)])
    let shifted = DetectedDevice(uid: "si", name: "Studio Interface", outputs: 8, inputs: 0,
                                 outputNames: (3...10).map { "ADAT \($0)" })
    XCTAssertEqual(draft().namedAdatBanks(device: "dev1", inputs: false, detected: [shifted]), [], "numbers 3–10 are no port's 1–8")
  }

  /// An ES-3 and a standalone ES-8 on the interface's own port take a named bank; a second module finds none free and
  /// keeps its free bank (and the line that says it is a guess).
  func testAddedModulesTakeANamedBank() {
    var d = draft()
    let es3 = d.addFromMenu("es3", device: "dev1", detected: [named])!
    XCTAssertEqual(m(d, es3).outs, Array(11...18))
    XCTAssertEqual(HardwareText.channelCaptions(for: m(d, es3), in: d, detected: [named]), [HardwareText.namedAdatLine("Studio Interface")])
    let es8 = d.addFromMenu("es8", device: "dev1", detected: [named])!
    XCTAssertEqual(m(d, es8).link, "adat")
    XCTAssertEqual(m(d, es8).outs, Array(1...8), "the named bank is the ES-3's: a free bank, a guess")
    XCTAssertEqual(HardwareText.channelCaptions(for: m(d, es8), in: d, detected: [named]),
                   [HardwareText.adatLine("Studio Interface"), HardwareText.adatCheckLine("es8", interface: "Studio Interface")])
    var e = draft()
    let solo = e.addFromMenu("es8", device: "dev1", detected: [named])!
    XCTAssertEqual(m(e, solo).outs, Array(11...18))
    XCTAssertEqual(m(e, solo).ins, Array(9...12), "its four inputs at positions 1–4 of the named input bank")
  }

  /// Only an actual change takes the named banks: the same connection chosen again, or an ES-7 fitted, keeps the channels.
  func testOnlyAChangeTakesTheNamedBanks() {
    var d = draft()
    let es3 = d.addFromMenu("es3", device: "dev1", detected: [named])!
    d.setFirstChannel(es3, inputs: false, first: 3)
    d.connectFromMenu(es3, to: d.connection(es3)!.id, detected: [named])
    XCTAssertEqual(m(d, es3).outs, Array(3...10), "the same choice again: the user's channels stay")
    let es6 = d.addFromMenu("es6", device: "dev1", detected: [named])!
    XCTAssertEqual(m(d, es6).ins, Array(9...14), "the named input bank, positions 1–6")
    d.setFirstChannel(es6, inputs: true, first: 1)
    d.setLightpipeFromMenu(es6, d.lightpipe(es6)!.id, detected: [named])
    XCTAssertEqual(m(d, es6).ins, Array(1...6))
    XCTAssertEqual(d.addFromMenu("es7", device: "dev1", detected: [named]), es6)
    XCTAssertEqual(m(d, es6).ins, Array(1...8), "fitting an ES-7 keeps the ES-6's map; its 7 and 8 follow")
  }

  /// No named bank (or the interface not connected): nothing changes, and the guess line stays.
  func testWithoutNamesNothingChanges() {
    var d = draft()
    let plain = DetectedDevice(uid: "si", name: "Studio Interface", outputs: 20, inputs: 16)
    let es3 = d.addFromMenu("es3", device: "dev1", detected: [plain])!
    XCTAssertFalse(d.useNamedAdatChannels(es3, detected: []))
    XCTAssertEqual(m(d, es3).outs, Array(1...8))
    XCTAssertEqual(HardwareText.channelCaptions(for: m(d, es3), in: d, detected: [plain]),
                   [HardwareText.adatCheckLine("es3", interface: "Studio Interface")])
  }

  /// The snapshot carries the names at their positions (an element of the wrong type reads "", a key of the wrong type
  /// reads none), and the page passes them on; the golden fixture's ES-8 has distinct names each way.
  func testTheSnapshotCarriesTheNames() throws {
    let json = """
    {"schema":7,"devices":[{"uid":"u","name":"B","outputs":3,"inputs":1,"rate":48000,"outputNames":["ADAT 1",3,"Out 3"],
     "inputNames":"none"}]}
    """
    let s = try Snapshot.decode(Data(json.utf8))
    XCTAssertEqual(s.devices.first?.outputNames, ["ADAT 1", "", "Out 3"], "positions kept")
    XCTAssertEqual(s.devices.first?.inputNames, [])
    XCTAssertEqual(HardwarePage.detected(s).first?.outputNames, ["ADAT 1", "", "Out 3"])
    let url = try XCTUnwrap(Bundle.module.url(forResource: "snapshot-studio-a", withExtension: "json", subdirectory: "Fixtures"))
    let a = try Snapshot.decode(Data(contentsOf: url))
    let es8 = try XCTUnwrap(a.devices.first { $0.uid == "ES8-UID" })
    XCTAssertEqual(es8.outputNames.count, 16)
    XCTAssertEqual(es8.inputNames.count, 12)
    XCTAssertEqual(es8.outputNames[15], "ES-8 out 16")
    XCTAssertEqual(es8.inputNames[11], "ES-8 in 12")
    XCTAssertEqual(es8.outputNames[0], "ES-8 out 1")
  }
}
