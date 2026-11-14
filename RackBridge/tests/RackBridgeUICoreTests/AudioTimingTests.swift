import XCTest
@testable import RackBridgeUICore

/// Instance and Rack, phase D (design §2.2): Audio and timing's two groups. Topology A (snapshot-studio-a): the ES-8
/// (dev1, running at 48 kHz, 128 frames; trim −1.25 ms and buffer 128 in the config) and a MOTU (dev2, not connected);
/// Live plays on the Clarett 8Pre. snapshot-running: one interface, "Clarett", which Live plays on.
final class AudioTimingTests: XCTestCase {
  private func page(_ s: Snapshot) -> HardwarePage {
    var p = HardwarePage()
    _ = p.follow(s, busy: false)
    return p
  }

  func testPlayingNowIsTheAppliedSetup() throws {
    let s = try Fixture.snapshot(Fixture.studioA)
    let m = AudioTiming(page(s), s)
    XCTAssertEqual(m.interfaces.map(\.name), ["ES-8", "UltraLite-mk5"])
    XCTAssertEqual(m.interfaces.map(\.status), ["running · 48 kHz · 128", "not connected: plug it in, or choose another in Rack › Edit setup"])
    XCTAssertEqual(m.interfaces.map(\.tone), [.secondary, .warning])
    XCTAssertNotNil(m.aligned, "the engine runs on another interface than Live's")
    XCTAssertNil(m.liveChange)
  }

  /// Review round 1: the process-wide trim applies in every configuration (the bridge adds it to every command), so the
  /// page always shows it; its line says how an interface's own trim adds to it.
  func testOneInterfaceThatLivePlaysOn() throws {
    let s = try Fixture.snapshot(Fixture.running)
    let m = AudioTiming(page(s), s)
    XCTAssertEqual(AudioTiming.playingTrimLine, "Shifts everything RackBridge plays against Live's audio, in 0.1 ms steps, "
                   + "whichever interface Live plays on. A module on an interface Live does not play on also gets that "
                   + "interface's timing trim (Part of the setup).")
    XCTAssertNil(m.aligned)
    XCTAssertEqual(m.rows.map(\.id), ["dev1"])
    XCTAssertEqual(m.rows.map(\.named), [false], "one interface: no name above its block")
    XCTAssertEqual(m.rows.map(\.trimInert), [true], "Live plays on it: its own timing trim has no effect")
  }

  func testAStoppedInterfaceAndItsStartError() throws {
    var s = try Fixture.snapshot(Fixture.studioA)
    s.bridge.state = .stopped
    s.studio.devices[0].status = "stopped"
    s.studio.devices[1].status = "offline"
    s.bridge.error = "device 'UltraLite-mk5' not found"
    let m = AudioTiming(page(s), s)
    XCTAssertEqual(m.interfaces.map(\.status), ["stopped", AudioTiming.notConnected])
    XCTAssertEqual(m.interfaces.map(\.tone), [.secondary, .warning])
    XCTAssertEqual(m.interfaces.map(\.startError), [nil, "device 'UltraLite-mk5' not found"])
  }

  /// Part of the setup: the draft's interfaces, each row saying when it differs from the applied value; an untouched
  /// row follows the applied value (also one another editor applies: no conflict state, design §2.3).
  func testTheDraftsRowsSayWhatChanged() throws {
    var s = try Fixture.snapshot(Fixture.studioA)
    var p = page(s)
    var m = AudioTiming(p, s)
    XCTAssertEqual(m.rows.map(\.id), ["dev1", "dev2"])
    XCTAssertEqual(m.rows.map(\.named), [true, true])
    XCTAssertEqual(m.rows.map(\.trimInert), [false, false])
    XCTAssertEqual(m.rows.map(\.trimChanged), [false, false])
    XCTAssertEqual(m.rows.map(\.bufferChanged), [false, false])
    p.edit(trim: "dev1", ms: 0.4)
    p.edit(buffer: "dev2", frames: 256)
    m = AudioTiming(p, s)
    XCTAssertEqual(m.rows.map(\.trimChanged), [true, false])
    XCTAssertEqual(m.rows.map(\.bufferChanged), [false, true])
    // Another editor applies dev1's buffer 64: the untouched buffer row follows it, the edited trim keeps its value.
    s.config.deviceBufferFrames = ["dev1": 64]
    _ = p.follow(s, busy: false)
    m = AudioTiming(p, s)
    XCTAssertEqual(p.bufferFrames("dev1", s), 64)
    XCTAssertEqual(p.deviceTrim("dev1", s), 0.4)
    XCTAssertEqual(m.rows.map(\.bufferChanged), [false, true])
    XCTAssertEqual(AudioTiming.rule, "A row you have not changed follows the applied setup, also one another RackBridge "
                   + "applies; a row you changed keeps your value and wins at Apply setup.")
  }

  /// The draft moves Live: which trim applies after Apply setup, in one line; the row of the interface Live will play on
  /// is greyed.
  func testADraftThatMovesLiveSaysWhichTrimApplies() throws {
    let s = try Fixture.snapshot(Fixture.studioA)
    var p = page(s)
    p.edit { $0.liveDevice = DraftLiveDevice() }   // "The same interface": the ES-8
    var m = AudioTiming(p, s)
    XCTAssertEqual(m.liveChange, "After Apply setup Live plays on ES-8: ES-8's timing trim below has no effect; for the "
                   + "modules on UltraLite-mk5, UltraLite-mk5's timing trim below is added to the one under Playing now.",
                   "several interfaces: the one Live plays on adds nothing, the other's trim still applies")
    XCTAssertEqual(m.rows.map(\.trimInert), [true, false])
    p.edit { $0.liveDevice = DraftLiveDevice(uid: "BuiltInSpeakerDevice", name: "MacBook Pro Speakers", channel: 1) }
    m = AudioTiming(p, s)
    XCTAssertEqual(m.liveChange, "After Apply setup Live plays on MacBook Pro Speakers: for the modules on each of ES-8 and "
                   + "UltraLite-mk5, that interface's timing trim below is added to the one under Playing now.")
    XCTAssertEqual(m.rows.map(\.trimInert), [false, false])
    let running = try Fixture.snapshot(Fixture.running)   // Live on the Clarett, RackBridge's own interface
    var q = page(running)
    q.edit { $0.liveDevice = DraftLiveDevice(uid: "BuiltInSpeakerDevice", name: "MacBook Pro Speakers", channel: 1) }
    m = AudioTiming(q, running)
    XCTAssertEqual(m.liveChange, "After Apply setup Live plays on MacBook Pro Speakers: for the modules on Clarett, "
                   + "Clarett's timing trim below is added to the one under Playing now.")
    XCTAssertEqual(m.rows.map(\.trimInert), [false])
    q = page(running)
    q.edit { $0.liveDevice = DraftLiveDevice() }   // "The same interface": a record that differs from the applied one
    XCTAssertEqual(AudioTiming(q, running).liveChange, "After Apply setup Live plays on Clarett: only the timing trim "
                   + "under Playing now applies; Clarett's below has no effect.", "one interface, Live on it")
  }

  /// Review round 1: a Live record with a UID and no name (valid in config.json) is named by the detected device with
  /// that UID, else by the UID; only the empty record is the interface it implies.
  func testALiveRecordWithAUidOnlyIsNamedByThatDevice() throws {
    let running = try Fixture.snapshot(Fixture.running)
    var p = page(running)
    p.edit { $0.liveDevice = DraftLiveDevice(uid: "BuiltInSpeakerDevice", name: "", channel: 1) }
    XCTAssertEqual(AudioTiming(p, running).liveChange?.hasPrefix("After Apply setup Live plays on MacBook Pro Speakers:"), true)
    p.edit { $0.liveDevice = DraftLiveDevice(uid: "USB-UID-7", name: "", channel: 1) }
    XCTAssertEqual(AudioTiming(p, running).liveChange?.hasPrefix("After Apply setup Live plays on USB-UID-7:"), true,
                   "not detected: the UID itself, never RackBridge's own interface")
    let detected = HardwarePage.detected(running)
    var empty = p.draft
    empty.liveDevice = DraftLiveDevice()
    XCTAssertEqual(AudioTiming.liveName(empty, detected: detected), "Clarett", "the empty record: the interface it implies")
  }

  /// Phase D: a place's focus flashes its row through the mark's highlight (one token per activation).
  func testAFocusFlashesItsRowLikeAMarksJump() throws {
    var p = page(try Fixture.snapshot(Fixture.studioA))
    let first = p.flash("audio.interface.dev1")
    XCTAssertEqual(p.highlighted, "audio.interface.dev1")
    XCTAssertNil(p.scrollTarget, "no request: the page scrolls itself")
    p.showInAdvanced(HardwarePage.AdvancedTarget.module("es3"))
    let second = try XCTUnwrap(p.takeScrollTarget())
    XCTAssertNotEqual(first.token, second.token)
    p.endHighlight(first.token)
    XCTAssertEqual(p.highlighted, "advanced.module.es3", "the earlier flash's end leaves the later one")
  }

  /// A readable refused setup can repeat a device id: both collections keep the first record of each id, so no two rows
  /// share an `Identifiable` id; the draft itself is left as it was read.
  func testARefusedSetupWithADuplicateDeviceIdShowsOneRowPerId() throws {
    var s = try Fixture.snapshot(Fixture.studioA)
    s.studio.json = s.studio.json.replacingOccurrences(of: "\"dev2\"", with: "\"dev1\"")
    let p = page(s)
    XCTAssertEqual(p.draft.devices.map(\.id), ["dev1", "dev1"], "the draft keeps what was read")
    let m = AudioTiming(p, s)
    XCTAssertEqual(m.interfaces.map(\.id), ["dev1"])
    XCTAssertEqual(m.interfaces.map(\.name), ["ES-8"], "the first record wins")
    XCTAssertEqual(m.rows.map(\.id), ["dev1"])
    XCTAssertEqual(m.rows.map(\.name), ["ES-8"])
    XCTAssertEqual(m.rows.map(\.named), [false], "one row: no name above its block")
  }

  /// The draft removes the current interface and chooses the one that remains (not connected) for Live: after Apply setup
  /// the output interface is Live's own, so only the process-wide trim applies and the remaining interface's is inert.
  func testRemovingTheCurrentInterfaceAndChoosingTheRemainingOneForLive() throws {
    let s = try Fixture.snapshot(Fixture.studioA)
    var p = page(s)
    p.edit {
      $0.removeDevice("dev1")
      $0.liveDevice = DraftLiveDevice(uid: "MOTU-UID", name: "UltraLite-mk5", channel: 1)
    }
    let m = AudioTiming(p, s)
    XCTAssertEqual(m.rows.map(\.id), ["dev2"])
    XCTAssertEqual(m.rows.map(\.trimInert), [true])
    XCTAssertEqual(m.liveChange, "After Apply setup Live plays on UltraLite-mk5: only the timing trim under Playing now "
                   + "applies; UltraLite-mk5's below has no effect.")
    p.edit { $0.liveDevice = DraftLiveDevice(uid: "", name: "ultralite-mk5", channel: 1) }
    p.edit { $0.devices[0].uid = "" }
    XCTAssertEqual(AudioTiming(p, s).rows.map(\.trimInert), [true], "a record with no UIDs: the same name")
    p.edit { $0.liveDevice = DraftLiveDevice(uid: "CL-UID", name: "Clarett 8Pre", channel: 1) }
    XCTAssertEqual(AudioTiming(p, s).rows.map(\.trimInert), [false], "Live on another interface")
  }
}
