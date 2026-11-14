import XCTest
@testable import RackBridgeUICore

/// Hardware page 0.2.1 (step 4): which rows the Audio interface section shows and which module groups follow, for no,
/// one and two interface records.
final class InterfaceSectionTests: XCTestCase {
  let es8 = DetectedDevice(uid: "es8-uid", name: "ES-8", outputs: 16, inputs: 12)
  let clarett = DetectedDevice(uid: "cl-uid", name: "Clarett 8Pre", outputs: 26, inputs: 20)
  let ntx = DetectedDevice(uid: "ntx-uid", name: "NTX-8CV", outputs: 8, inputs: 0)
  let es9 = DetectedDevice(uid: "es9-uid", name: "ES-9", outputs: 16, inputs: 14)

  /// No record (after Remove interface, a fresh or unreadable setup): the connected interfaces as Add rows, with the
  /// catalogue's suggestions and the generic interface's entry; no module group.
  func testNoRecordOffersTheConnectedInterfaces() {
    let d = HardwareDraft()
    let section = d.interfaceSection(detected: [es8, clarett, ntx, es9])
    XCTAssertTrue(section.records.isEmpty)
    XCTAssertTrue(section.groups.isEmpty)
    XCTAssertNil(section.severalLine)
    XCTAssertEqual(section.addRows.map(\.device.uid), ["es8-uid", "cl-uid", "ntx-uid", "es9-uid"])
    XCTAssertEqual(section.addRows[0].suggestion?.type, "es8")
    XCTAssertEqual(section.addRows[0].suggestion?.title, "add an ES-8 here")
    XCTAssertFalse(section.addRows[0].generic, "an Expert Sleepers USB interface takes no generic interface")
    XCTAssertNil(section.addRows[1].suggestion, "the Clarett: Add, and add an interface here")
    XCTAssertTrue(section.addRows[1].generic)
    XCTAssertEqual(section.addRows[2].suggestion?.type, "ntx8cv", "the NTX-8CV's suggestion adds the NTX-8CV module")
    XCTAssertEqual(section.addRows[2].suggestion?.title, "add an NTX-8CV here")
    XCTAssertEqual(section.addRows[3].suggestion?.type, "es9")
    XCTAssertEqual(section.addRows[0].title, "ES-8 · 16 out / 12 in")
    XCTAssertEqual(HardwareDraft.emptyInterfaceLine, "Choose the interface RackBridge plays on")
  }

  /// One record: its row, no Add rows (the others are in Change…'s menu), one group headed "Modules".
  func testOneRecordIsTheRowAndOneModulesGroup() {
    var d = HardwareDraft()
    d.addDevice(uid: "cl-uid", name: "Clarett 8Pre")
    let section = d.interfaceSection(detected: [es8, clarett])
    XCTAssertEqual(section.records, ["dev1"])
    XCTAssertTrue(section.addRows.isEmpty, "the other connected interfaces are no longer listed")
    XCTAssertNil(section.severalLine)
    XCTAssertEqual(section.groups, [HardwareDraft.ModuleGroup(device: "dev1", title: "Modules")])
  }

  /// Several records (the reader allows four): every record keeps its row and its group, headed by its name; one line
  /// says this version plays on one interface at a time. Nothing dropped or merged.
  func testTwoRecordsKeepTheirRowsAndGroups() {
    var d = HardwareDraft()
    d.addDevice(uid: "es8-uid", name: "ES-8")
    d.addDevice(uid: "ntx-uid", name: "NTX-8CV")
    d.addBase("es8", device: "dev1")
    d.addBase("ntx8cv", device: "dev2")
    let section = d.interfaceSection(detected: [es8])
    XCTAssertEqual(section.records, ["dev1", "dev2"])
    XCTAssertTrue(section.addRows.isEmpty)
    XCTAssertEqual(section.severalLine, "This version plays on one interface at a time.")
    XCTAssertEqual(section.groups, [HardwareDraft.ModuleGroup(device: "dev1", title: "Modules · ES-8"),
                                    HardwareDraft.ModuleGroup(device: "dev2", title: "Modules · NTX-8CV")])
  }
}
