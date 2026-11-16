import XCTest
@testable import RackBridgeUICore

/// Instance and Rack, phase E (design §4.2): the notice table. Each notice's predicate and its one action; the rack's
/// problem (`RackProblem`: refused, lost, offline, stopped) at most once, in that precedence; the other notices listed
/// beside it as before, whatever the bridge's state.
final class NoticesTests: XCTestCase {
  /// Instance 1 playing on the migrated ES-8 setup (interface "dev1", "Clarett"), Live on it at its rate.
  private func playing(_ edit: (inout Snapshot) -> Void = { _ in }) -> Snapshot {
    var s = Snapshot()
    s.instanceId = 1
    s.useMigratedStudio()
    s.studio.devices[0].status = "running"
    s.hostSampleRate = 48000
    s.bridge.state = .running
    s.bridge.device = "Clarett"
    s.bridge.sampleRate = 48000
    s.bridge.bufferFrames = 128
    s.bridge.renderOrder = BridgeStatus.afterHost
    edit(&s)
    return s
  }

  private func ids(_ s: Snapshot) -> [String] { Notices.list(for: s).map(\.id) }
  private func notice(_ s: Snapshot, _ id: String) -> Notice? { Notices.list(for: s).first { $0.id == id } }

  private let refused: (inout Snapshot) -> Void = { s in
    s.studio.refused = "modules[1]: unknown type 'esx8md'"
    s.bridge.state = .stopped
    s.bridge.error = "config.json: studio refused: modules[1]: unknown type 'esx8md'"
    s.studio.devices[0].status = "error"
  }
  private let lost: (inout Snapshot) -> Void = { s in
    s.bridge.state = .lost
    s.studio.devices[0].status = "offline"   // unplugged while playing: the record resolves to nothing either
  }
  private let offline: (inout Snapshot) -> Void = { s in
    s.bridge.state = .stopped
    s.bridge.error = "'Clarett' is not connected"
    s.studio.devices[0].status = "offline"
  }
  private let stopped: (inout Snapshot) -> Void = { s in
    s.bridge.state = .stopped
    s.studio.devices[0].status = "stopped"
  }

  func testAPlayingRackHasNoProblem() {
    XCTAssertNil(RackProblem(playing()))
    XCTAssertEqual(ids(playing()), [])
    XCTAssertNil(RackProblem(playing { $0.bridge.state = .unknown }), "no state known yet (before the first start)")
  }

  /// refused: `studio.refused` set (the bridge never starts it). Show: Edit setup at the refused setup's reason.
  func testRefused() throws {
    let s = playing(refused)
    XCTAssertEqual(RackProblem(s), .refused("modules[1]: unknown type 'esx8md'"))
    XCTAssertEqual(ids(s), ["refused"])
    let n = try XCTUnwrap(notice(s, "refused"))
    XCTAssertEqual(n.level, .error)
    XCTAssertEqual(n.text, "The setup in config.json was refused; nothing plays until a working setup is applied.")
    XCTAssertEqual(n.action, .show(.setup(focus: .refused)))
    XCTAssertEqual(ids(try Fixture.snapshot(Fixture.studioRefused)), ["refused"], "the plug-in's refused snapshot")
  }

  /// lost: as 0.2.1 (its text, Restart audio).
  func testLost() throws {
    let s = playing(lost)
    XCTAssertEqual(RackProblem(s), .lost(device: "Clarett"))
    XCTAssertEqual(ids(s), ["lost"], "not also offline")
    let n = try XCTUnwrap(notice(s, "lost"))
    XCTAssertEqual(n.text, "Reconnect Clarett, then press Restart audio.")
    XCTAssertEqual(n.action, .restartAudio)
    XCTAssertEqual(notice(playing { lost(&$0); $0.bridge.device = "" }, "lost")?.text,
                   "Reconnect the device, then press Restart audio.")
  }

  /// offline: the instance's interface record has status offline (design §2.4: the first use and an unplugged cable).
  /// Show: Edit setup at the Audio interface. Another interface of the setup offline is not this notice.
  func testOffline() throws {
    let s = playing(offline)
    XCTAssertEqual(RackProblem(s), .offline(interface: "Clarett"))
    XCTAssertEqual(ids(s), ["offline"], "not also stopped")
    let n = try XCTUnwrap(notice(s, "offline"))
    XCTAssertEqual(n.level, .warning)
    XCTAssertEqual(n.text, "The saved setup plays on Clarett, which is not connected. Plug it in, or choose another interface.")
    XCTAssertEqual(n.action, .show(.setup(focus: .audioInterface)))
    XCTAssertEqual(RackProblem(playing { offline(&$0); $0.studio.devices[0].name = "" }), .offline(interface: "dev1"),
                   "a record without a name: its id")
    let a = try Fixture.snapshot(Fixture.studioA)   // the MOTU on dev2 offline, the instance playing on dev1
    XCTAssertEqual(a.studio.devices.map(\.status), ["running", "offline"])
    XCTAssertNil(Notices.offlineInterface(a), "another interface of the setup")
    XCTAssertFalse(ids(a).contains("offline"))
    var onMotu = a
    onMotu.instanceDevice = "dev2"
    XCTAssertEqual(Notices.offlineInterface(onMotu), "UltraLite-mk5", "the instance's own interface")
  }

  /// stopped: the bridge stopped or failed, none of the three above. Show: Audio and timing at Playing now.
  func testStopped() throws {
    let s = playing(stopped)
    XCTAssertEqual(RackProblem(s), .stopped(failed: false, reason: ""))
    let n = try XCTUnwrap(notice(s, "stopped"))
    XCTAssertEqual(n.level, .warning)
    XCTAssertEqual(n.text, "The audio interface is not running, so nothing plays.")
    XCTAssertEqual(n.action, .show(.audio(focus: .playing)))
    let failed = playing { stopped(&$0); $0.bridge.state = .error; $0.bridge.error = "could not read the sample rate of 'Clarett'" }
    XCTAssertEqual(RackProblem(failed), .stopped(failed: true, reason: "could not read the sample rate of 'Clarett'"))
    XCTAssertEqual(notice(failed, "stopped")?.level, .error)
    XCTAssertEqual(ids(try Fixture.snapshot(Fixture.noDevice)), ["stopped"], "the plug-in's snapshot with no device")
  }

  /// reconnected: the last start failed for want of the interface, which is connected again: Restart audio, no Show.
  func testReconnected() throws {
    for error in ["'Clarett' is not connected", "device 'Clarett' not found"] {
      for state in [BridgeState.stopped, .error] {
        let s = playing { stopped(&$0); $0.bridge.state = state; $0.bridge.error = error }
        XCTAssertEqual(RackProblem(s), .reconnected(interface: "Clarett"), error)
        for rack in [false, true] {
          let n = try XCTUnwrap(Notices.list(for: s, rack: rack).first)
          XCTAssertEqual(n.text, "Clarett is connected again. Press Restart audio.")
          XCTAssertEqual(n.action, .restartAudio)
          XCTAssertEqual(n.level, .warning)
          XCTAssertEqual(n.id, "reconnected")
        }
        XCTAssertEqual(RackOverview(s).recovery?.button, "Restart audio")
        XCTAssertEqual(RackOverview(s).recovery?.action, .restartAudio)
        XCTAssertEqual(RackOverview(s).recovery?.text, "Clarett is connected again. Press Restart audio.")
      }
    }
    // A UID-only record (no name): the id, as the offline notice names it.
    let unnamed = playing { stopped(&$0); $0.studio.devices[0].name = ""; $0.bridge.error = "'' is not connected" }
    XCTAssertEqual(RackProblem(unnamed), .reconnected(interface: "dev1"))
    for rack in [false, true] {
      let n = try XCTUnwrap(Notices.list(for: unnamed, rack: rack).first)
      XCTAssertEqual(n.text, "dev1 is connected again. Press Restart audio.")
      XCTAssertEqual(n.action, .restartAudio)
    }
    XCTAssertEqual(RackProblem(playing { stopped(&$0); $0.bridge.error = "Live's device '' is not connected" }),
                   .stopped(failed: false, reason: "Live's device '' is not connected"))
    XCTAssertFalse(RackProblem.missingInterfaceError("' is not connected"))
    XCTAssertEqual(RackProblem(playing(offline)), .offline(interface: "Clarett"), "still unplugged")
    let other = playing { stopped(&$0); $0.bridge.state = .error; $0.bridge.error = "could not read the sample rate of 'Clarett'" }
    XCTAssertEqual(RackProblem(other), .stopped(failed: true, reason: "could not read the sample rate of 'Clarett'"))
    let live = playing { stopped(&$0); $0.bridge.state = .error; $0.bridge.error = "Live's device 'Clarett' is not connected" }
    XCTAssertEqual(RackProblem(live), .stopped(failed: true, reason: "Live's device 'Clarett' is not connected"))
    XCTAssertEqual(notice(live, "stopped")?.action, .show(.audio(focus: .playing)))
  }

  /// noInterface: stopped, and the applied setup has no record of the instance's interface (the bridge's "config: the
  /// setup has no device"). Show: Edit setup at the Audio interface, where its Add rows are (Audio and timing has no row
  /// for it and cannot add one).
  func testNoInterface() throws {
    let s = playing { s in
      s.bridge.state = .stopped
      s.bridge.error = "config: the studio has no device"
      s.studio.devices = []
    }
    XCTAssertEqual(RackProblem(s), .noInterface)
    let n = try XCTUnwrap(notice(s, "noInterface"))
    XCTAssertEqual(n.text, "No audio interface is chosen yet, so nothing plays. Choose the one RackBridge plays on.")
    XCTAssertEqual(n.level, .warning, "Phase G: a new install's setup starts empty")
    XCTAssertEqual(n.action, .show(.setup(focus: .audioInterface)))
    XCTAssertEqual(ids(s), ["noInterface"], "not also stopped")
    XCTAssertEqual(RackProblem(playing { stopped(&$0); $0.instanceDevice = "dev2" }), .noInterface, "no record of its own")
    XCTAssertNil(RackProblem(playing { $0.studio.devices = [] }), "playing: no problem, whatever the records say")
  }

  /// Design §2.1 and review round 1: the rack header has no status line, so there the refused and the stopped notices say
  /// why; the instance level keeps the short text beside its status line, which says it.
  func testTheRackLevelSaysWhy() throws {
    let refusedSnap = playing(refused)
    XCTAssertEqual(Notices.list(for: refusedSnap, rack: true).first?.text,
                   "The setup in config.json was refused: modules[1]: unknown type 'esx8md'. Nothing plays until a working "
                   + "setup is applied.")
    XCTAssertEqual(Notices.list(for: refusedSnap).first?.text,
                   "The setup in config.json was refused; nothing plays until a working setup is applied.")
    let failed = playing { stopped(&$0); $0.bridge.state = .error; $0.bridge.error = "could not read the sample rate of 'Clarett'" }
    XCTAssertEqual(Notices.list(for: failed, rack: true).first?.text,
                   "The audio interface is not running: could not read the sample rate of 'Clarett'")
    XCTAssertEqual(Notices.list(for: failed).first?.text, "The audio interface is not running, so nothing plays.")
    XCTAssertEqual(Notices.list(for: playing(stopped), rack: true).first?.text,
                   "The audio interface is not running, so nothing plays.", "no reason given: the short text")
    XCTAssertEqual(Notices.list(for: failed, rack: true).map(\.action), Notices.list(for: failed).map(\.action),
                   "the same action on both levels")
  }

  /// A Show to the page the editor is on is kept while its row is off screen (pressing it scrolls there and flashes the
  /// row) and dropped, text kept, once the row is on screen; a notice with no row there never keeps it. Other pages, and no
  /// place given: as before.
  func testShowOnItsOwnPageIsDroppedOnlyWhileItsRowIsOnScreen() throws {
    let s = playing { stopped(&$0) }   // the interface stopped: Show leads to Audio and timing at Playing now
    let plain = try XCTUnwrap(Notices.list(for: s, rack: true).first)
    XCTAssertEqual(plain.action, .show(.audio(focus: .playing)))
    let row = AudioFocus.playing.row
    for here in [Place.audio(focus: nil), .audio(focus: .playing), .audio(focus: .interface("dev1"))] {
      XCTAssertEqual(Notices.list(for: s, rack: true, place: here).first?.action, plain.action, "on \(here): row off screen, kept")
      XCTAssertEqual(Notices.list(for: s, rack: true, place: here, visibleRows: ["audio.timingTrim"]).first?.action, plain.action,
                     "another row on screen: kept")
      let n = try XCTUnwrap(Notices.list(for: s, rack: true, place: here, visibleRows: [row]).first)
      XCTAssertNil(n.action, "on \(here): its row is on screen")
      XCTAssertEqual(n.text, plain.text, "the text stays")
      XCTAssertEqual(n.id, plain.id)
      XCTAssertEqual(n.level, plain.level)
    }
    for elsewhere in [Place.rack, .setup(focus: nil), .diagnostics, .role] {
      XCTAssertEqual(Notices.list(for: s, rack: true, place: elsewhere, visibleRows: [row]).first?.action, plain.action, "on \(elsewhere)")
    }
    XCTAssertEqual(Notices.list(for: s, rack: true, visibleRows: [row]).first?.action, plain.action, "no place given")
    // A Show with no row on its page is dropped there; Restart audio is never touched.
    XCTAssertNil(Notices.dropShowHere([Notice(level: .info, text: "t", action: .show(.diagnostics), id: "d")], place: .diagnostics).first?.action)
    XCTAssertEqual(Notices.dropShowHere([Notice(level: .error, text: "t", action: .restartAudio, id: "lost")],
                                        place: .audio(focus: nil), visibleRows: [row]).first?.action, .restartAudio)
    let setup = playing(offline)
    XCTAssertEqual(Notices.list(for: setup, rack: true, place: .setup(focus: nil)).first?.action, .show(.setup(focus: .audioInterface)))
    XCTAssertNil(Notices.list(for: setup, rack: true, place: .setup(focus: .livePlaysOn), visibleRows: [SetupFocus.audioInterface.row]).first?.action)
  }

  /// The whole order: no slot, the rack's problem (the reason nothing plays), a refused command, the rewind, Live elsewhere,
  /// the rates, the bridge's warning, the clock pending. A first-time user reads the problem before a long refusal.
  func testTheWholeOrder() {
    // The interface not connected while the engine runs (the record offline) keeps every running notice possible.
    let all: (inout Snapshot) -> Void = { s in
      self.offline(&s)
      s.bridge.state = .running
      s.instanceId = 0
      s.commandError = "unknown command \"x\""
      s.bridge.restartRequested = true
      s.bridge.warning = "w"
    }
    XCTAssertEqual(ids(playing { all(&$0); $0.hostSampleRate = 44100 }),
                   ["slot", "offline", "command", "rewind", "liveElsewhere", "bridgeWarning"])
    XCTAssertEqual(ids(playing {
      all(&$0)
      $0.bridge.renderOrder = BridgeStatus.beforeHost
      $0.bridge.foreign = true
      $0.bridge.liveRate = 44100
      $0.instance.role = "clock"
      $0.instance.clock.clockPort = "es5.gate1"
    }), ["slot", "offline", "command", "rewind", "order", "rate", "bridgeWarning", "clockPending"])
    XCTAssertEqual(ids(playing { $0.commandError = "x"; refused(&$0) }), ["refused", "command"], "refused, then its command")
  }

  /// Of refused, lost, offline, no interface and stopped at most one is listed, in that order of precedence.
  func testThePrecedence() {
    XCTAssertEqual(ids(playing { lost(&$0); refused(&$0) }), ["refused"])
    XCTAssertEqual(ids(playing { offline(&$0); refused(&$0) }), ["refused"])
    XCTAssertEqual(ids(playing { offline(&$0); $0.bridge.state = .lost }), ["lost"])
    XCTAssertEqual(ids(playing { offline(&$0); $0.bridge.state = .error }), ["offline"])
    XCTAssertEqual(ids(playing { stopped(&$0); $0.bridge.state = .error }), ["stopped"])
    XCTAssertEqual(ids(playing { refused(&$0); $0.studio.devices = [] }), ["refused"])
  }

  /// The other notices keep their place and their action around the problem, whatever the state (design §2.1).
  func testTheOtherNoticesStayBesideTheProblem() throws {
    let s = playing { s in
      offline(&s)
      s.instanceId = 0
      s.commandError = "unknown command \"x\""
      s.bridge.restartRequested = true
      s.bridge.warning = "silence not confirmed before stop"
    }
    let n = Notices.list(for: s)
    XCTAssertEqual(n.map(\.id), ["slot", "offline", "command", "rewind", "bridgeWarning"])
    XCTAssertEqual(n.map(\.action), [nil, .show(.setup(focus: .audioInterface)), nil, nil, nil])
  }

  /// liveElsewhere: Show opens Edit setup at Live plays on (Restart audio cannot cure it); order keeps Restart audio and
  /// names the place by its path; the rate stays information; the clock pending has no action.
  func testTheRunningNoticesActions() throws {
    let elsewhere = playing { $0.hostSampleRate = 44100 }
    let l = try XCTUnwrap(notice(elsewhere, "liveElsewhere"))
    XCTAssertEqual(l.action, .show(.setup(focus: .livePlaysOn)))
    XCTAssertEqual(l.text, "Live runs at 44.1 kHz, Clarett at 48 kHz. If Live plays on another interface, choose it under "
                   + "“Live plays on”.")
    let order = try XCTUnwrap(notice(playing { $0.bridge.renderOrder = BridgeStatus.beforeHost }, "order"))
    XCTAssertEqual(order.action, .restartAudio)
    XCTAssertTrue(order.text.hasSuffix("choose it in Rack › Edit setup › Live plays on."))
    let rate = try XCTUnwrap(notice(playing { $0.bridge.foreign = true; $0.bridge.liveRate = 44100 }, "rate"))
    XCTAssertNil(rate.action)
    var clock = playing()
    clock.instance.clock.clockPort = "es5.gate1"
    XCTAssertEqual(Notices.list(for: clock).map(\.action), [nil], "clockPending")
  }

  /// The header's "and N more" line (no button, secondary): none while every notice fits at its one-line height; else the
  /// count of the notices the cut leaves out, their texts in its tooltip and its accessibility label.
  func testTheAndMoreHint() throws {
    func hint(_ s: Snapshot) -> NoticeHint? { Notices.hint(for: Notices.list(for: s), maxHeight: 72, spacing: 4) }
    XCTAssertNil(hint(playing()), "no notice")
    XCTAssertNil(hint(playing { offline(&$0); $0.bridge.restartRequested = true; $0.bridge.warning = "w" }), "20 + 16 + 16 + 8 = 60 fits")
    let crowded = playing { s in
      offline(&s)
      s.commandError = "unknown command \"x\""
      s.bridge.restartRequested = true
      s.bridge.warning = "silence not confirmed before stop"
      s.bridge.state = .running
      s.bridge.renderOrder = BridgeStatus.beforeHost
      s.bridge.foreign = true
      s.bridge.liveRate = 44100
    }
    XCTAssertEqual(ids(crowded), ["offline", "command", "rewind", "order", "rate", "bridgeWarning"])
    let h = try XCTUnwrap(hint(crowded))
    XCTAssertEqual(h.count, 4, "the two buttons' rows (20 + 4 + 20) leave 55 - 44 = 11 pt, less than a row and its spacing")
    XCTAssertEqual(h.text, "and 4 more")
    XCTAssertEqual(h.leftOut.map(\.id), ["command", "rewind", "rate", "bridgeWarning"])
    XCTAssertEqual(h.tooltip, h.leftOut.map(\.text).joined(separator: "\n"))
    XCTAssertTrue(h.accessibilityLabel.hasPrefix("and 4 more: "))
    XCTAssertTrue(h.accessibilityLabel.contains("silence not confirmed before stop"))
    let four = (0..<4).map { Notice(level: .info, text: "n\($0)", action: nil, id: "n\($0)") }
    let two = try XCTUnwrap(Notices.hint(for: four, maxHeight: 72, spacing: 4))
    XCTAssertEqual(two.text, "and 2 more", "four lines need 76 > 72; two rows beside the line")
    XCTAssertEqual(two.tooltip, "n2\nn3")
    XCTAssertNil(Notices.hint(for: Array(four.prefix(3)), maxHeight: 72, spacing: 4), "three lines fit: 3 x 16 + 8 = 56")
  }
}
