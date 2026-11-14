import XCTest
@testable import RackBridgeUICore

/// Instance and Rack, phase A: the places, their level, where Back goes and what the headers call them.
final class PlaceTests: XCTestCase {
  private let rackPages = Place.LegacyPage.allCases.map { Place.legacy($0, from: .rack) }

  func testLevelsAndBack() {
    XCTAssertFalse(Place.role.isRack)
    XCTAssertNil(Place.role.back, "the role page has no Back")
    XCTAssertTrue(Place.rack.isRack)
    XCTAssertEqual(Place.rack.back, .role)
    for p in rackPages {
      XCTAssertTrue(p.isRack, "\(p)")
      XCTAssertEqual(p.back, .rack, "\(p): Back returns to the hub")
    }
    let fromVoice = Place.legacy(.calibrate, from: .voice(2))
    XCTAssertFalse(fromVoice.isRack, "opened from a voice row: the instance level")
    XCTAssertEqual(fromVoice.back, .role, "Back returns to the Voice page")
  }

  func testOnlyCalibrateOpensFromAVoiceRow() {
    XCTAssertTrue(Place.role.isValid)
    XCTAssertTrue(Place.rack.isValid)
    for p in rackPages { XCTAssertTrue(p.isValid, "\(p)") }
    for n in 1...4 { XCTAssertTrue(Place.legacy(.calibrate, from: .voice(n)).isValid, "voice \(n)") }
    XCTAssertFalse(Place.legacy(.calibrate, from: .voice(0)).isValid)
    XCTAssertFalse(Place.legacy(.calibrate, from: .voice(5)).isValid)
    for page in [Place.LegacyPage.ports, .hardware, .device] {
      XCTAssertFalse(Place.legacy(page, from: .voice(1)).isValid, "\(page) is not opened from a voice row")
    }
  }

  func testCalibrationPlaces() {
    XCTAssertTrue(Place.legacy(.calibrate, from: .rack).isCalibration)
    XCTAssertTrue(Place.legacy(.calibrate, from: .voice(3)).isCalibration)
    XCTAssertFalse(Place.role.isCalibration)
    XCTAssertFalse(Place.rack.isCalibration)
    for page in [Place.LegacyPage.ports, .hardware, .device] { XCTAssertFalse(Place.legacy(page, from: .rack).isCalibration) }
  }

  func testTitles() {
    XCTAssertNil(Place.role.title)
    XCTAssertEqual(Place.rack.title, "Rack")
    XCTAssertEqual(rackPages.map(\.title), ["Ports", "Hardware", "Device", "Calibrate"])
    XCTAssertEqual(Place.legacy(.calibrate, from: .voice(1)).title, "Calibrate")
  }

  /// A measure like the button font's: 7.5 pt a Latin character, 15 pt a wide (CJK) one; 150 pt is 20 Latin characters.
  private let width: (String) -> Double = { s in s.unicodeScalars.reduce(0) { $0 + ($1.value >= 0x2E80 ? 15 : 7.5) } }

  func testBackTitles() {
    XCTAssertNil(Place.role.backTitle(label: "Lead", width: width))
    XCTAssertEqual(Place.rack.backTitle(label: "Lead", width: width), "Back to \"Lead\"")
    XCTAssertEqual(Place.rack.backTitle(label: "  ", width: width), "Back", "no label: no empty quotes")
    XCTAssertEqual(Place.rack.backTitle(label: "Lead synth with a very long track name", width: width),
                   "Back to \"Lead synth…rack name\"", "shortened in the middle to 150 pt")
    let twenty = String(repeating: "x", count: 20)
    XCTAssertEqual(Place.rack.backTitle(label: twenty, width: width), "Back to \"\(twenty)\"", "150 pt stay whole")
    // Twenty CJK characters (60 bytes, inside the plug-in's 64-byte label) are twice as wide: cut to 150 pt.
    let cjk = "鍵盤とシンセサイザーのリード音色トラック名"
    let fitted = Place.rack.backTitle(label: cjk, width: width) ?? ""
    XCTAssertEqual(fitted, "Back to \"鍵盤とシン…ラック名\"")
    XCTAssertLessThanOrEqual(width(String(fitted.dropFirst("Back to \"".count).dropLast())), Place.labelWidth)
    XCTAssertEqual(Place.legacy(.ports, from: .rack).backTitle(label: "Lead", width: width), "Rack")
    XCTAssertEqual(Place.legacy(.calibrate, from: .voice(1)).backTitle(label: "Lead", width: width), "Voice")
  }
}
