import XCTest
@testable import RackBridgeUICore

final class ChoicesTests: XCTestCase {
  func testListsMatchThePlugInsNames() {
    XCTAssertEqual(Choices.roles.map(\.id), ["clock", "voice", "cv", "mixer"])   // M4: config.cpp roleName
    XCTAssertEqual(Choices.roles.map(\.title), ["Clock", "Voice", "CV", "Mixer"])
    XCTAssertEqual(Choices.pitchModes.map(\.id), ["calibrated", "raw"])          // config.cpp pitchModeName
    XCTAssertEqual(Choices.voiceModes.map(\.id), ["mono", "poly"])
    XCTAssertEqual(Choices.velocityRanges.map(\.id), ["5v", "8v"])
    XCTAssertEqual(Choices.velocityRanges.map(\.title), ["0–5 V", "0–8 V"])
    XCTAssertEqual(Choices.modSources.map(\.id), ["modwheel", "aftertouch"])
    XCTAssertEqual(Choices.modSources.map(\.title), ["Mod wheel", "Aftertouch"])
    XCTAssertEqual(Choices.cvRanges.map(\.id), ["pm5", "0to5", "0to10", "pm10"])
    XCTAssertEqual(Choices.cvRanges.map(\.title), ["±5 V", "0–5 V", "0–10 V", "±10 V"])
    XCTAssertEqual(Choices.title(of: "poly", in: Choices.voiceModes), "Poly")
    XCTAssertEqual(Choices.title(of: "weird", in: Choices.voiceModes), "weird")
  }

  /// The CV page's volts readout: the slider's percent through the slot's range, as the engine's cvFraction × 10 V.
  func testCvVolts() {
    XCTAssertEqual(CvVolts.volts(percent: 0, range: "pm5"), -5)
    XCTAssertEqual(CvVolts.volts(percent: 50, range: "pm5"), 0)
    XCTAssertEqual(CvVolts.volts(percent: 100, range: "pm5"), 5)
    XCTAssertEqual(CvVolts.volts(percent: 50, range: "0to5"), 2.5)
    XCTAssertEqual(CvVolts.volts(percent: 25, range: "0to10"), 2.5)
    XCTAssertEqual(CvVolts.volts(percent: 75, range: "pm10"), 5)
    XCTAssertEqual(CvVolts.volts(percent: 50, range: "weird"), 2.5, "an unknown range reads as 0–5 V, the plug-in's default")
    XCTAssertEqual(CvVolts.volts(percent: 120, range: "0to5"), 5, "clamped")
    XCTAssertEqual(CvVolts.volts(percent: .nan, range: "0to5"), 0)
    XCTAssertEqual(CvVolts.text(-2.5), "-2.50 V")
    XCTAssertEqual(CvVolts.text(0), "0.00 V")
    XCTAssertEqual(CvVolts.text(5), "+5.00 V")
  }

  /// The Table picker: Linear first, then the library's names; a chosen name the library lacks gets its own
  /// row so the picker can show it.
  func testTableChoice() {
    let (opts, sel) = TableChoice.options(names: ["out2 Cwejman VCO-6 green", "Linear check"], chosen: "")
    XCTAssertEqual(opts.map(\.id), ["", "out2 Cwejman VCO-6 green", "Linear check"])
    XCTAssertEqual(opts.first?.title, "Linear (uncalibrated)")
    XCTAssertEqual(opts.first?.id, "", "the stored value stays empty")
    XCTAssertEqual(sel, "")
    let (missing, msel) = TableChoice.options(names: ["A"], chosen: "B")
    XCTAssertEqual(msel, "B")
    XCTAssertEqual(missing.map(\.title), ["Linear (uncalibrated)", "A", "B (missing)"])
    XCTAssertEqual(missing.last?.found, false)
  }
}
