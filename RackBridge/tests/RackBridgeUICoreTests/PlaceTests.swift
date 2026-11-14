import XCTest
@testable import RackBridgeUICore

/// Instance and Rack, phases A to D: the places, their level, where Back goes and what the headers call them; what the
/// calibration page shows; the rows a place's focus names.
final class PlaceTests: XCTestCase {
  private let rackPages: [Place] = [.setup(focus: nil), .setup(focus: .livePlaysOn), .audio(focus: nil),
                                    .audio(focus: .interface("dev1")), .diagnostics]
  private let jack = Place.jack(port: "es8.out3")

  func testLevelsAndBack() {
    XCTAssertFalse(Place.role.isRack)
    XCTAssertNil(Place.role.back, "the role page has no Back")
    XCTAssertTrue(Place.rack.isRack)
    XCTAssertEqual(Place.rack.back, .role)
    for p in rackPages + [jack] {
      XCTAssertTrue(p.isRack, "\(p)")
      XCTAssertEqual(p.back, .rack, "\(p): Back returns to the overview")
    }
    for p in [Place.calibrate(voice: 2), .tables] {
      XCTAssertFalse(p.isRack, "\(p): the instance level")
      XCTAssertEqual(p.back, .role, "\(p): Back returns to the Voice page")
    }
  }

  func testACalibrationPageNamesAVoiceInOneToFourAndAJackAPort() {
    XCTAssertTrue(Place.role.isValid)
    XCTAssertTrue(Place.rack.isValid)
    XCTAssertTrue(Place.tables.isValid)
    for p in rackPages { XCTAssertTrue(p.isValid, "\(p)") }
    for n in 1...4 { XCTAssertTrue(Place.calibrate(voice: n).isValid, "voice \(n)") }
    XCTAssertFalse(Place.calibrate(voice: 0).isValid)
    XCTAssertFalse(Place.calibrate(voice: 5).isValid)
    XCTAssertTrue(jack.isValid)
    XCTAssertFalse(Place.jack(port: "").isValid)
  }

  /// Phase C: the jack is a maintenance place (a test level, an input trim run) but not a calibration place, so `go`
  /// moves from one jack straight to another (Previous, Next).
  func testCalibrationAndMaintenancePlaces() {
    XCTAssertTrue(Place.calibrate(voice: 3).isCalibration)
    XCTAssertTrue(Place.calibrate(voice: 3).isMaintenance)
    XCTAssertFalse(jack.isCalibration)
    XCTAssertTrue(jack.isMaintenance)
    for p in [Place.role, .rack, .tables] + rackPages {
      XCTAssertFalse(p.isCalibration, "\(p)")
      XCTAssertFalse(p.isMaintenance, "\(p): holds no panel, level or run")
    }
  }

  func testTitles() {
    XCTAssertNil(Place.role.title)
    XCTAssertEqual(Place.rack.title, "Rack")
    XCTAssertEqual(rackPages.map(\.title), ["Edit setup", "Edit setup", "Audio and timing", "Audio and timing", "Diagnostics"],
                   "a focus does not change the page's name")
    XCTAssertEqual(Place.calibrate(voice: 2).title, "Voice 2 calibration")
    XCTAssertEqual(Place.tables.title, "Calibration tables")
    XCTAssertEqual(jack.title, "es8.out3")
    let ports = [StudioPort(name: "es8.out3", label: "ES-8 out 3", kind: "level", module: "es8", device: "dev1", channel: 3)]
    XCTAssertEqual(jack.title(ports: ports), "ES-8 out 3", "the header shows the jack's label")
    XCTAssertEqual(Place.jack(port: "es9.out1").title(ports: ports), "es9.out1", "a port the setup lacks: its name")
    XCTAssertEqual(Place.rack.title(ports: ports), "Rack")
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
    for p in rackPages { XCTAssertEqual(p.backTitle(label: "Lead", width: width), "Rack", "\(p)") }
    XCTAssertEqual(jack.backTitle(label: "Lead", width: width), "Rack")
    XCTAssertEqual(Place.calibrate(voice: 1).backTitle(label: "Lead", width: width), "Voice")
    XCTAssertEqual(Place.tables.backTitle(label: "Lead", width: width), "Voice")
  }

  /// Phase D: a focus names the page's row (phase E's notices and Edit setup's custom mark open the page there); each
  /// focus is a place of its own (`go` moves between them; `ContentView` keys the page on it). Return applies the setup
  /// only on Edit setup, whatever its focus.
  func testFocusRowsAndEditSetup() {
    XCTAssertEqual(SetupFocus.audioInterface.row, "setup.audioInterface")
    XCTAssertEqual(SetupFocus.livePlaysOn.row, "setup.livePlaysOn")
    XCTAssertEqual([AudioFocus.playing, .timingTrim, .inputs, .interface("dev2")].map(\.row),
                   ["audio.playing", "audio.timingTrim", "audio.inputs", "audio.interface.dev2"])
    XCTAssertNotEqual(Place.audio(focus: nil), .audio(focus: .inputs))
    XCTAssertTrue(Place.setup(focus: nil).isSetup)
    XCTAssertTrue(Place.setup(focus: .audioInterface).isSetup)
    for p in [Place.role, .rack, .audio(focus: nil), .diagnostics, jack, .tables] { XCTAssertFalse(p.isSetup, "\(p)") }
  }

  /// Phase B: the calibration page's three states, derived from the request and the snapshot. A latched refusal wins
  /// (a refused re-open leaves an aborted panel of that voice showing); otherwise the panel shows while the snapshot
  /// shows this voice's, whatever the request says; "Opening…" until then.
  func testCalibratePage() {
    var s = Snapshot()
    s.instance.role = "voice"
    XCTAssertEqual(CalibratePage.of(voice: 1, request: .requested, snapshot: s),
                   .opening("Opening the calibration panel for voice 1…"))
    XCTAssertEqual(CalibratePage.of(voice: 1, request: nil, snapshot: s), .opening("Opening the calibration panel for voice 1…"))
    s.calibration.voice = 2
    XCTAssertEqual(CalibratePage.of(voice: 1, request: .open, snapshot: s), .opening("Opening the calibration panel for voice 1…"),
                   "another voice's panel is not this page's")
    s.calibration.voice = 1
    s.calibration.phase = .aborted
    XCTAssertEqual(CalibratePage.of(voice: 1, request: .open, snapshot: s), .panel, "an aborted panel shows, with its message")
    XCTAssertEqual(CalibratePage.of(voice: 1, request: .requested, snapshot: s), .panel)
    XCTAssertEqual(CalibratePage.of(voice: 1, request: .refused("the ports are being updated; try again"), snapshot: s),
                   .refused("The calibration panel did not open: the ports are being updated; try again."))
    XCTAssertEqual(CalibratePage.of(voice: 2, request: .refused("voice 1 of 'Bass' is calibrating"), snapshot: Snapshot()),
                   .refused("The calibration panel did not open: voice 1 of 'Bass' is calibrating."))
  }
}
