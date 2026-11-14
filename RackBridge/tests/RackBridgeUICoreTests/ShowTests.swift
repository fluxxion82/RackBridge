import XCTest
@testable import RackBridgeUICore

/// Instance and Rack, phase E: a notice's Show. Where it leads, named by its path; on the page it points to it scrolls
/// instead of going (design §4.2); it is enabled exactly where pressing it does something (`EditorCore.canShow`): never
/// while the editor takes no input, never from a calibration page or a jack straight into a calibration page.
final class ShowTests: XCTestCase {
  private let t0 = Date(timeIntervalSinceReferenceDate: 20_000)

  /// A Voice instance (3, "Lead") on the migrated ES-8 setup, voice 1 on ES-8 out 1 and voice 2 on ES-8 out 2, playing.
  private func base(_ edit: (inout Snapshot) -> Void = { _ in }) -> Snapshot {
    var s = Snapshot()
    s.instanceId = 3
    s.instance.label = "Lead"
    s.instance.role = "voice"
    s.instance.voice.voices = 2
    s.instance.voice.slots[0].pitchPort = "es8.out1"
    s.instance.voice.slots[1].pitchPort = "es8.out2"
    s.bridge.state = .running
    s.useMigratedStudio()
    edit(&s)
    return s
  }

  private func core(_ s: Snapshot) -> EditorCore {
    var c = EditorCore()
    _ = c.receive(try! JSONEncoder().encode(s), now: t0)
    return c
  }

  func testPathsAndRows() {
    XCTAssertEqual(Place.setup(focus: .audioInterface).path, "Rack › Edit setup › Audio interface")
    XCTAssertEqual(Place.setup(focus: .livePlaysOn).path, "Rack › Edit setup › Live plays on")
    XCTAssertEqual(Place.setup(focus: .refused).path, "Rack › Edit setup › Setup refused")
    XCTAssertEqual(Place.audio(focus: .playing).path, "Rack › Audio and timing › Playing now")
    XCTAssertEqual(Place.setup(focus: nil).path, "Rack › Edit setup")
    XCTAssertEqual(Place.diagnostics.path, "Rack › Diagnostics")
    XCTAssertEqual(Place.calibrate(voice: 2).path, "Voice 2 calibration")
    XCTAssertEqual(SetupFocus.refused.row, "setup.refused")
  }

  func testOnThePageItPointsToShowScrolls() {
    XCTAssertEqual(Place.setup(focus: nil).rowInPlace(for: .setup(focus: .livePlaysOn)), "setup.livePlaysOn")
    XCTAssertEqual(Place.setup(focus: .audioInterface).rowInPlace(for: .setup(focus: .audioInterface)), "setup.audioInterface",
                   "the place itself: the row again")
    XCTAssertEqual(Place.audio(focus: .interface("dev2")).rowInPlace(for: .audio(focus: .playing)), "audio.playing")
    XCTAssertNil(Place.audio(focus: nil).rowInPlace(for: .setup(focus: .livePlaysOn)), "another page: go")
    XCTAssertNil(Place.setup(focus: .livePlaysOn).rowInPlace(for: .setup(focus: nil)), "no row named")
    for p in [Place.role, .rack, .jack(port: "es8.out1"), .calibrate(voice: 1), .tables, .diagnostics] {
      XCTAssertNil(p.rowInPlace(for: .setup(focus: .refused)), "\(p)")
    }
  }

  func testShowIsEnabledWhereItDoesSomething() {
    var c = core(base())
    let live = Place.setup(focus: .livePlaysOn)
    XCTAssertTrue(c.canShow(live), "from the role page: go")
    _ = c.go(.rack, now: t0)
    _ = c.go(.setup(focus: nil), now: t0)
    XCTAssertTrue(c.canShow(live), "on Edit setup: scroll")
    XCTAssertTrue(c.canShow(.audio(focus: .playing)), "another rack page: go")
    _ = c.go(.rack, now: t0)
    _ = c.go(live, now: t0)
    XCTAssertFalse(c.canGo(live))
    XCTAssertTrue(c.canShow(live), "on the place itself: scroll again, where go would refuse")
    _ = c.go(.rack, now: t0)
    XCTAssertFalse(c.canShow(.rack), "the place shown, no row: nothing to do")
  }

  func testShowIsRefusedWhileTheEditorTakesNoInput() {
    var c = core(base())
    _ = c.send(.restart, now: t0)
    XCTAssertFalse(c.editable)
    for p in [Place.setup(focus: .livePlaysOn), .setup(focus: .refused), .audio(focus: .playing)] { XCTAssertFalse(c.canShow(p), "\(p)") }
    XCTAssertFalse(EditorCore().canShow(.audio(focus: .playing)), "no snapshot")
  }

  /// The rule between calibration places: no notice leads to one (design §4.2), and a Show that did would be disabled
  /// from a calibration page or a jack, as `go` refuses it there. From a calibration page a Show to a rack place goes,
  /// closing the panel first.
  func testShowNeverLeadsStraightIntoACalibrationPage() {
    var c = core(base { s in
      s.calibration.voice = 1
      s.calibration.phase = .idle
      s.calibration.holder = CalibrationHolder(instanceId: 3, voice: 1, label: "Lead")
    })
    XCTAssertEqual(c.go(.calibrate(voice: 1), now: t0), [], "the panel open already: nothing sent")
    XCTAssertEqual(c.place, .calibrate(voice: 1))
    XCTAssertFalse(c.canShow(.calibrate(voice: 2)))
    XCTAssertEqual(c.go(.calibrate(voice: 2), now: t0), [])
    XCTAssertEqual(c.place, .calibrate(voice: 1))
    XCTAssertTrue(c.canShow(.setup(focus: .livePlaysOn)))
    XCTAssertEqual(c.go(.setup(focus: .livePlaysOn), now: t0), [.send(.closeCalibration), .send(.closeInputTrim)])
    _ = c.go(.rack, now: t0)
    _ = c.go(.jack(port: "es8.out3"), now: t0)
    XCTAssertFalse(c.canShow(.calibrate(voice: 1)), "from a jack")
  }
}
