import XCTest
@testable import RackBridgeUICore

final class StatusTextTests: XCTestCase {
  private func running() -> Snapshot {
    var s = Snapshot()
    s.instanceId = 1
    s.hostSampleRate = 44100
    s.hostBlockSize = 512
    s.bridge.state = .running
    s.bridge.device = "Clarett 8Pre"
    s.bridge.sampleRate = 44100
    s.bridge.bufferFrames = 512
    s.bridge.clocks = 1
    s.bridge.renderOrder = BridgeStatus.afterHost
    return s
  }

  func testFormats() {
    XCTAssertEqual(StatusText.sampleRate(44100), "44.1 kHz")
    XCTAssertEqual(StatusText.sampleRate(48000), "48 kHz")
    XCTAssertEqual(StatusText.sampleRate(96000), "96 kHz")
    XCTAssertEqual(StatusText.sampleRate(0), "–")
    XCTAssertEqual(StatusText.count(0), "0")
    XCTAssertEqual(StatusText.count(9999), "9999")
    XCTAssertEqual(StatusText.count(12_345), "12.3k")
    XCTAssertEqual(StatusText.count(1_234_567), "1.23M")
    XCTAssertEqual(StatusText.count(4_560_000_000), "4.56G")
    XCTAssertEqual(StatusText.trim(0), "0.0 ms")
    XCTAssertEqual(StatusText.trim(-0.04), "0.0 ms")
    XCTAssertEqual(StatusText.trim(1.5), "+1.5 ms")
    XCTAssertEqual(StatusText.trim(-0.3), "-0.3 ms")
  }

  func testPillLinesEndWithTheStateAndStartWithTheFullLine() {
    var b = BridgeStatus()
    b.state = .running
    b.device = "Clarett 8Pre"
    b.sampleRate = 44100
    b.bufferFrames = 1024
    XCTAssertEqual(StatusText.pillLines(b), ["Running · Clarett 8Pre · 44.1 kHz · 1024 frames",
                                             "Running · 44.1 kHz · 1024 frames", "Running · 1024 frames", "Running"])
    b.state = .error
    b.error = ""
    XCTAssertEqual(StatusText.pillLines(b), ["Error"], "no duplicate candidate (the view identifies them by text)")
    b.state = .stopped
    b.device = ""
    XCTAssertEqual(StatusText.pillLines(b), ["Stopped · no device", "Stopped"])
    b.state = .lost
    XCTAssertEqual(StatusText.pillLines(b), ["Device lost · no device", "Device lost"])
  }

  /// Review of 2c269ec, finding 1: a stopped, lost or failed bridge with a reason never shortens to the state word.
  func testPillLinesKeepTheBridgesReason() {
    var b = BridgeStatus()
    b.device = "Clarett 8Pre"
    b.error = "another RackBridge bridge owns the hardware"
    b.state = .error
    XCTAssertEqual(StatusText.pillLines(b), ["Error · another RackBridge bridge owns the hardware"])
    b.state = .stopped
    XCTAssertEqual(StatusText.pillLines(b), ["Stopped · another RackBridge bridge owns the hardware"])
    b.state = .lost
    XCTAssertEqual(StatusText.pillLines(b), ["Device lost · another RackBridge bridge owns the hardware"])
  }

  /// The bridge's generic "device lost" reason repeats the label: the device is shown instead.
  func testLostWithTheGenericReasonNamesTheDevice() {
    var b = BridgeStatus()
    b.state = .lost
    b.device = "ES-8"
    for reason in ["device lost", "Device Lost", " device lost "] {
      b.error = reason
      XCTAssertEqual(StatusText.statusLine(b), "Device lost · ES-8", reason)
      XCTAssertEqual(StatusText.pillLines(b), ["Device lost · ES-8", "Device lost"], reason)
    }
    b.error = "device disappeared"
    XCTAssertEqual(StatusText.statusLine(b), "Device lost · device disappeared")
    XCTAssertEqual(StatusText.pillLines(b), ["Device lost · device disappeared"])
  }

  func testStatusLines() {
    var b = BridgeStatus()
    b.state = .running
    b.device = "Clarett 8Pre"
    b.sampleRate = 44100
    b.bufferFrames = 512
    XCTAssertEqual(StatusText.statusLine(b), "Running · Clarett 8Pre · 44.1 kHz · 512 frames")
    XCTAssertEqual(StatusText.timingLine(trimMs: 0, bridge: b), "trim 0.0 ms · 512 frames at 44.1 kHz")
    b.state = .stopped
    XCTAssertEqual(StatusText.statusLine(b), "Stopped · Clarett 8Pre")
    XCTAssertEqual(StatusText.timingLine(trimMs: -1.2, bridge: b), "trim -1.2 ms · device not running")
    b.state = .lost
    b.error = "device disappeared"
    XCTAssertEqual(StatusText.statusLine(b), "Device lost · device disappeared")
    b.state = .error
    b.error = "device 'Clarett' not found"
    XCTAssertEqual(StatusText.statusLine(b), "Error · device 'Clarett' not found")
  }

  func testCountersFlagProblems() {
    var b = BridgeStatus()
    b.late = 3
    b.cycles = 20_000
    b.renderOrder = BridgeStatus.afterHost
    let c = StatusText.counters(b)
    XCTAssertEqual(c.first { $0.name == "late" }, StatusText.Counter(name: "late", value: "3", alarming: true))
    XCTAssertEqual(c.first { $0.name == "dropped" }?.alarming, false)
    XCTAssertEqual(c.first { $0.name == "cycles" }?.value, "20.0k")
    XCTAssertEqual(c.first { $0.name == "render order" }?.value, "after-host")
    XCTAssertEqual(Set(c.map(\.name)).count, c.count)
  }

  /// clocks leads the table; refused (a port another clock drives) is a problem, fenced (routine after a grant) is not.
  func testClocksRefusedAndFencedCounters() {
    var b = BridgeStatus()
    b.clocks = 2
    b.refused = 13
    b.fenced = 14
    let c = StatusText.counters(b)
    XCTAssertEqual(c.first, StatusText.Counter(name: "clocks", value: "2", alarming: false))
    XCTAssertEqual(c.first { $0.name == "refused" }, StatusText.Counter(name: "refused", value: "13", alarming: true))
    XCTAssertEqual(c.first { $0.name == "fenced" }, StatusText.Counter(name: "fenced", value: "14", alarming: false))
    let names = c.map(\.name)
    XCTAssertEqual(names.firstIndex(of: "refused"), names.firstIndex(of: "rejected")! + 1)
    XCTAssertEqual(names.firstIndex(of: "fenced"), names.firstIndex(of: "refused")! + 1)
    b.refused = 0
    XCTAssertEqual(StatusText.counters(b).first { $0.name == "refused" }?.alarming, false)
  }

  func testAHealthyRunningInstanceHasNoNotices() {
    XCTAssertEqual(Notices.list(for: running()), [])
  }

  /// The IO cycle identity handles a host block above or below the device buffer: the sizes are shown on the
  /// Device page, never raised as a notice.
  func testHostBlockSizeIsInformationOnly() {
    var s = running()
    s.lastBlockFrames = 512
    XCTAssertEqual(StatusText.blockLine(s), "Live block 512 · device buffer 512 · last block 512 · offset 0")
    for block in [1024, 256, 0] {
      s.hostBlockSize = block
      XCTAssertEqual(Notices.list(for: s), [], "host block \(block)")
    }
    s.hostBlockSize = 2048
    s.lastBlockFrames = 256
    s.lastCycleOffset = 256
    XCTAssertEqual(StatusText.blockLine(s), "Live block 2048 · device buffer 512 · last block 256 · offset 256")
    s.hostBlockSize = 0
    s.bridge.state = .stopped
    XCTAssertEqual(StatusText.blockLine(s), "Live block – · device buffer – · last block 256 · offset 256")
  }

  /// M7 (Task 16): Live on another device is supported (a foreign engine); differing rates are information, said only
  /// while foreign. On Live's own device as the studio records it, a differing rate is no information but the Gate F
  /// deduction that Live plays elsewhere (testLiveOnAnotherDeviceThanTheStudioSaysPointsToTheHardwarePage).
  func testSampleRateWarningRule() {
    var s = running()
    s.hostSampleRate = 48000
    XCTAssertEqual(Notices.list(for: s).map(\.id), ["liveElsewhere"], "not foreign: no rate information; Live plays elsewhere")
    s.bridge.foreign = true
    s.bridge.device = "ES-8"
    s.bridge.liveRate = 48000
    let n = Notices.list(for: s)
    XCTAssertEqual(n.map(\.id), ["rate"])
    XCTAssertEqual(n.first?.text, "Live's device runs at 48 kHz, ES-8 at 44.1 kHz")
    XCTAssertEqual(n.first?.level, .info)
    s.bridge.liveRate = 0   // the tap not running yet: the host's rate stands for Live's device
    XCTAssertEqual(Notices.list(for: s).first?.text, "Live's device runs at 48 kHz, ES-8 at 44.1 kHz")
    s.bridge.liveRate = 44100
    XCTAssertFalse(Notices.sampleRateMismatch(s), "the same rate")
    s.bridge.liveRate = 48000
    s.bridge.state = .stopped
    XCTAssertFalse(Notices.sampleRateMismatch(s))
  }

  /// The Device page's timing lines while foreign (v8 review F9/F1, v9.1, v9.12; T16-1: Δ, the Live blocks held, the
  /// engine's buffer, the counters a user reports): nothing on Live's own device.
  func testTimingLines() {
    var b = BridgeStatus()
    b.device = "ES-8"
    b.bufferFrames = 64
    var t = TimelineStatus(locks: 1, losses: 0, maxBlocksPerCycle: 2)
    XCTAssertNil(StatusText.timing(b, t), "not foreign")
    b.foreign = true
    b.commonDelayMs = 1.3
    b.deltaMs = 1.27
    b.liveBlocksHeld = 16
    XCTAssertEqual(StatusText.timing(b, t),
                   StatusText.Timing(aligned: "Devices aligned 1.3 ms after Live's audio · Δ 1.3 ms · up to 16 Live blocks held · ES-8 buffer 64 frames",
                                     timeline: "Live timeline: locked 1×, lost 0×, at most 2 blocks per Live cycle",
                                     counters: "No losses · Live breaks 0 · destination breaks 0"))
    b.commonDelayMs = 16.833
    XCTAssertEqual(StatusText.timing(b, t)?.aligned,
                   "Devices aligned 16.8 ms after Live's audio · Δ 1.3 ms · up to 16 Live blocks held · ES-8 buffer 64 frames", "one decimal")
    b.deltaMs = -0.26
    b.device = ""
    XCTAssertEqual(StatusText.timing(b, t)?.aligned,
                   "Devices aligned 16.8 ms after Live's audio · Δ -0.3 ms · up to 16 Live blocks held · buffer 64 frames")
    t.held = true
    t.reason = "dropout"
    t.losses = 1
    t.lossesBy.dropout = 1
    t.lastLoss = "dropout"
    XCTAssertEqual(StatusText.timing(b, t)?.timeline,
                   "Live timeline: locked 1×, lost 1×, at most 2 blocks per Live cycle · held: dropout")
    t.reason = "no record"   // v9.1: the tap's first second after a start
    XCTAssertEqual(StatusText.timing(b, t)?.timeline,
                   "Live timeline: locked 1×, lost 1×, at most 2 blocks per Live cycle · held: waiting for Live's timeline")
    b.liveError = "Live's device 'Clarett 8Pre': device lost; timing stopped"   // T16-1: the error has a line of its own
    XCTAssertEqual(StatusText.timing(b, t)?.timeline,
                   "Live timeline: locked 1×, lost 1×, at most 2 blocks per Live cycle · held: Live's timing stopped")
    t.held = false
    b.cuts = 1   // v9.12: the cut counters while either is above 0
    XCTAssertEqual(StatusText.timing(b, t)?.timeline,
                   "Live timeline: locked 1×, lost 1×, at most 2 blocks per Live cycle · cut 1×, fenced 0×")
    b.cuts = 0
    b.cutFenced = 3
    XCTAssertEqual(StatusText.timing(b, t)?.timeline,
                   "Live timeline: locked 1×, lost 1×, at most 2 blocks per Live cycle · cut 0×, fenced 3×")
    // T16-1: the losses by reason with the last one, the corroborated breaks, the filters' outliers.
    t.losses = 3
    t.lossesBy.stale = 2
    t.lastLoss = "stale"
    t.liveBreaks = 2
    b.cutRecord.events = 1   // Task 15c: the destination breaks (the cut record's eligible events) beside Live's
    XCTAssertEqual(StatusText.timing(b, t)?.counters, "Losses: stale 2, dropout 1 (last stale) · Live breaks 2 · destination breaks 1")
    t.filter = TimelineStatus.Filter(liveReanchors: 1, liveOutliers: 37, deviceReanchors: 0, deviceOutliers: 4, liveLargeOutliers: 3)
    b.device = "ES-8"
    XCTAssertEqual(StatusText.timing(b, t)?.counters,
                   "Losses: stale 2, dropout 1 (last stale) · Live breaks 2 · destination breaks 1 · outliers: Live 37 (3 over 1 ms), ES-8 4")
  }

  /// The plug-in's foreign fixture (snapshot-foreign.json): held after a dropout, one cut and two fenced commands.
  func testTimingLinesOnTheForeignFixture() throws {
    let s = try Fixture.snapshot(Fixture.foreign)
    XCTAssertEqual(StatusText.timing(s.bridge, s.timeline),
                   StatusText.Timing(aligned: "Devices aligned 6.0 ms after Live's audio · Δ 5.8 ms · up to 8 Live blocks held · ES-8 buffer 64 frames",
                                     timeline: "Live timeline: locked 1×, lost 1×, at most 2 blocks per Live cycle · held: dropout · cut 1×, fenced 2×",
                                     counters: "Losses: dropout 1 (last dropout) · Live breaks 1 · destination breaks 1 · outliers: Live 37 (3 over 1 ms), ES-8 4"))
    XCTAssertEqual(StatusText.liveRow(s), "Clarett 8Pre · 48 kHz · 256 frames")
    XCTAssertEqual(StatusText.deviceLines(s.bridge),
                   [PanelLine(text: "Latency residual: ES-3: +0.4 ms against ES-8", tone: .secondary),
                    PanelLine(text: "ES-3 is on a drift-corrected sub-device", tone: .warning)])
    XCTAssertNil(StatusText.timing(try Fixture.snapshot(Fixture.running).bridge, TimelineStatus()))
    XCTAssertEqual(StatusText.lastRestart(s.bridge), "last restart: buffer, ES-8, 128 -> 64; started")   // Task 15c (GD-3)
    XCTAssertNil(StatusText.lastRestart(try Fixture.snapshot(Fixture.running).bridge))
  }

  /// Task 15c (GD-3): the last restart's line names its cause, device and fact, and how its start ended.
  func testLastRestartLine() {
    var b = BridgeStatus()
    XCTAssertNil(StatusText.lastRestart(b))
    b.restarts = [RestartAttempt(attempt: 4, cause: "latency", device: "ES-8", detail: "stream 2 latency 0 -> 12",
                                 fromGeneration: 2, toGeneration: 5, result: "started"),
                  RestartAttempt(attempt: 5, cause: "restart audio", device: "ES-8", detail: "", fromGeneration: 5,
                                 toGeneration: 0, result: "refused: device 'ES-8' not found")]
    XCTAssertEqual(StatusText.lastRestart(b), "last restart: restart audio, ES-8; refused: device 'ES-8' not found")
    b.restarts.removeLast()
    XCTAssertEqual(StatusText.lastRestart(b), "last restart: latency, ES-8, stream 2 latency 0 -> 12; started")
  }

  /// T16-1: the Device page's "Live" row in every state: Live's device, its rate and buffer while the tap runs, the
  /// host's rate otherwise; "–" when nothing is known.
  func testLiveRow() throws {
    var s = Snapshot()
    XCTAssertEqual(StatusText.liveRow(s), "–")
    s.hostSampleRate = 44100
    XCTAssertEqual(StatusText.liveRow(s), "44.1 kHz")
    s.bridge.liveDevice = "Clarett 8Pre"
    XCTAssertEqual(StatusText.liveRow(s), "Clarett 8Pre · 44.1 kHz", "on the engine's device, or stopped: the host's rate")
    s.bridge.foreign = true
    XCTAssertEqual(StatusText.liveRow(s), "Clarett 8Pre · rate unknown", "foreign, the tap not running")
    s.bridge.liveRate = 48000
    s.bridge.liveBufferFrames = 128
    XCTAssertEqual(StatusText.liveRow(s), "Clarett 8Pre · 48 kHz · 128 frames")
    s.bridge.liveDevice = ""
    XCTAssertEqual(StatusText.liveRow(s), "Live's device · 48 kHz · 128 frames")
    XCTAssertEqual(StatusText.liveRow(try Fixture.snapshot(Fixture.running)), "Clarett 8Pre · 48 kHz")
  }

  /// T16-1: residuals, the device's notices and Live's error, each a line, in any state (the error whenever it is set,
  /// not only while the timeline is held for want of a record); nothing when none is set.
  func testDeviceLines() throws {
    var b = BridgeStatus()
    XCTAssertEqual(StatusText.deviceLines(b), [])
    b.liveError = "Live's device 'Clarett 8Pre': device lost; timing stopped"
    XCTAssertEqual(StatusText.deviceLines(b), [PanelLine(text: "Live's device 'Clarett 8Pre': device lost; timing stopped", tone: .error)])
    b.deviceNotices = ["deviceBufferFrames.dev1 is not applied: 'Clarett 8Pre' is Live's device, whose buffer Live sets"]
    b.residuals = ["ES-3: +0.4 ms against ES-8", "MOTU: -0.2 ms against ES-8"]
    XCTAssertEqual(StatusText.deviceLines(b).map(\.tone), [.secondary, .secondary, .warning, .error])
    XCTAssertEqual(StatusText.deviceLines(b)[1].text, "Latency residual: MOTU: -0.2 ms against ES-8")
    XCTAssertEqual(StatusText.deviceLines(try Fixture.snapshot(Fixture.running).bridge), [])
  }

  /// v9.12 (T15-1): an input the device cannot carry, said under the meters while the inputs are read.
  func testInputsSkippedNote() {
    var i = InputsStatus()
    i.skipped = "ES-8 in 2: device input 100 does not exist"
    XCTAssertNil(StatusText.inputsSkipped(i), "inputs off: inputError says why")
    i.on = true
    XCTAssertEqual(StatusText.inputsSkipped(i), "Left out: ES-8 in 2: device input 100 does not exist")
    i.skipped = nil
    XCTAssertNil(StatusText.inputsSkipped(i))
    var s = Snapshot()
    s.useMigratedStudio()
    s.inputs.allowed = true
    s.inputs.enabled = true
    s.inputs.on = true
    s.inputs.skipped = "ES-8 in 4: device input 16 does not exist"
    XCTAssertEqual(InputsModel(s).lines, [PanelLine(text: "Left out: ES-8 in 4: device input 16 does not exist", tone: .warning)])
  }

  func testRenderOrderBeforeHostAsksForARestart() {
    var s = running()
    s.bridge.renderOrder = BridgeStatus.beforeHost
    let n = Notices.list(for: s)
    XCTAssertEqual(n.map(\.id), ["order"])
    XCTAssertEqual(n.first?.action, .restartAudio)
    XCTAssertTrue(n.first!.text.contains("Press Restart audio"))
  }

  /// Gate F fixes (M2, Note 1; review #4): only what cannot hold on one shared device says Live plays elsewhere: Live's
  /// rate against the engine device's (a device runs at one rate). Block sizes prove nothing (a host's maximum, a split
  /// block, an offline render's 4096): the render-order notice then keeps Restart audio and names the other cure.
  func testLiveOnAnotherDeviceThanTheStudioSaysPointsToTheHardwarePage() {
    var s = running()   // 44.1 kHz, 512 frames on both sides
    s.bridge.device = "ES-8"
    s.bridge.renderOrder = BridgeStatus.beforeHost
    var n = Notices.list(for: s)
    XCTAssertEqual(n.map(\.id), ["order"])
    XCTAssertEqual(n.first?.action, .restartAudio)
    XCTAssertEqual(n.first?.text, "RackBridge renders before Live in each cycle: loop resets land one buffer late. Press Restart "
                   + "audio, or, if Live plays on another interface, choose it in Rack › Edit setup › Live plays on.")
    // M2: Live on the Clarett at 64, the ES-8 at 512, both at 48 kHz: block sizes are no evidence.
    s.hostSampleRate = 48000
    s.bridge.sampleRate = 48000
    s.hostBlockSize = 64
    s.lastBlockFrames = 64
    XCTAssertEqual(Notices.list(for: s).map(\.id), ["order"])
    s.hostBlockSize = 1024   // one device: a host maximum above the buffer and a split block; an offline render's 4096
    s.lastBlockFrames = 128
    XCTAssertEqual(Notices.list(for: s).map(\.id), ["order"])
    s.hostBlockSize = 4096
    s.lastBlockFrames = 4096
    s.bridge.renderOrder = BridgeStatus.afterHost
    XCTAssertEqual(Notices.list(for: s).map(\.id), [])
    // The rates differ: Live cannot be on the ES-8.
    s.hostSampleRate = 44100
    n = Notices.list(for: s)
    XCTAssertEqual(n.map(\.id), ["liveElsewhere"])
    XCTAssertEqual(n.first?.level, .warning)
    XCTAssertEqual(n.first?.action, .show(.setup(focus: .livePlaysOn)), "Restart audio cannot cure it; Show opens Live plays on")
    // Confirmation #2: what is known, not a verdict (an offline render or a rate change in progress gives it on one device).
    XCTAssertEqual(n.first?.text, "Live runs at 44.1 kHz, ES-8 at 48 kHz. If Live plays on another interface, choose it under "
                   + "“Live plays on”.")
    s.bridge.renderOrder = BridgeStatus.beforeHost
    XCTAssertEqual(Notices.list(for: s).map(\.id), ["liveElsewhere"], "in place of the order notice")
    s.bridge.foreign = true   // the studio has Live elsewhere: the foreign engine's own lines apply
    XCTAssertFalse(Notices.list(for: s).map(\.id).contains("liveElsewhere"))
    s.bridge.foreign = false
    s.bridge.state = .stopped
    XCTAssertFalse(Notices.list(for: s).map(\.id).contains("liveElsewhere"))
  }

  func testClockPendingNotice() {
    var s = running()
    // Nothing chosen: nothing pending.
    XCTAssertEqual(Notices.list(for: s), [])
    s.instance.clock.resetPort = "es5.gate3"
    s.bridge.clockActive = true
    XCTAssertEqual(Notices.list(for: s), [], "set and active")
    s.bridge.clockActive = false
    let n = Notices.list(for: s)
    XCTAssertEqual(n.map(\.id), ["clockPending"], "set and inactive")
    XCTAssertEqual(n.first?.level, .info)
    XCTAssertEqual(n.first?.text, "Clock ports chosen; the clock is not running yet (retrying)")
    s.instance.role = "voice"
    XCTAssertEqual(Notices.list(for: s), [], "the Voice role keeps its clock ports but drives no clock")

    // Only for a running device whose renderer has not taken the clock's ports yet: not for a stopped or lost
    // device, nor for a refused port (each has its own line).
    s = running()
    s.instance.clock.clockPort = "es5.gate1"
    s.bridge.clockActive = false
    XCTAssertEqual(Notices.list(for: s).map(\.id), ["clockPending"], "running, set, no error, inactive")
    for state in [BridgeState.stopped, .lost, .error, .unknown] {
      var t = s
      t.bridge.state = state
      XCTAssertFalse(Notices.list(for: t).map(\.id).contains("clockPending"), "\(state)")
    }
    var refused = s
    refused.portErrors[Signal.clock] = "taken by Main Clock (clock)"
    XCTAssertFalse(Notices.list(for: refused).map(\.id).contains("clockPending"), "the chosen port is refused")
    refused.instance.clock.resetPort = "es5.gate3"
    XCTAssertFalse(Notices.list(for: refused).map(\.id).contains("clockPending"), "one of two set ports is refused")
    var two = s
    two.instance.clock.resetPort = "es5.gate3"
    two.portErrors[Signal.reset] = "ES-5 disabled"
    XCTAssertFalse(Notices.list(for: two).map(\.id).contains("clockPending"), "the second chosen port is refused")
    var other = s
    other.portErrors[Signal.reset] = "ES-5 disabled"   // an error on a signal with no port chosen does not count
    XCTAssertEqual(Notices.list(for: other).map(\.id), ["clockPending"])
  }

  func testErrorsAndWarningsInOrder() {
    var s = running()
    s.instanceId = 0
    s.commandError = "unknown command \"x\""
    s.bridge.state = .lost
    s.bridge.restartRequested = true
    s.bridge.warning = "silence not confirmed before stop"
    let n = Notices.list(for: s)
    XCTAssertEqual(n.map(\.id), ["slot", "lost", "command", "rewind", "bridgeWarning"])
    XCTAssertEqual(n[0].text, "No free instance slot; reload the plug-in.")
    XCTAssertEqual(n[1].action, .restartAudio)
    XCTAssertEqual(n[2].text, "Command refused: unknown command \"x\"")
    XCTAssertEqual(n[4].text, "silence not confirmed before stop")
  }

  /// Instance and Rack §2.1: the instance header says "Playing" beside the green dot while the bridge runs, and today's
  /// whole line in any other state.
  func testInstanceLine() {
    var b = running().bridge
    XCTAssertEqual(StatusText.instanceLine(b), "Playing")
    b.state = .stopped
    b.error = "ES-8 is not connected"
    XCTAssertEqual(StatusText.instanceLine(b), "Stopped · ES-8 is not connected")
    b.state = .lost
    b.error = ""
    XCTAssertEqual(StatusText.instanceLine(b), "Device lost · Clarett 8Pre")
    b.state = .error
    XCTAssertEqual(StatusText.instanceLine(b), "Error")
    b.state = .unknown
    XCTAssertEqual(StatusText.instanceLine(b), "Unknown state")
  }

  /// Instance and Rack, phase A: the engine's and the plug-in's fixed texts that name a 0.2.1 page read as the place that
  /// has it now, wherever `plain` shows them (the status line, the command notice, the refused frame).
  func testPlainNamesThePlacesNotThePages() {
    let usb = "ES-8 over USB plays on device outputs 1–8 and inputs 1–4, but its saved channels are the Clarett's ADAT "
      + "ones (outs 11–18, ins 13–16): on the Hardware page, use the ES-8's USB channels"
    let fixed = "ES-8 over USB plays on device outputs 1–8 and inputs 1–4, but its saved channels are the Clarett's ADAT "
      + "ones (outs 11–18, ins 13–16): in Rack › Edit setup, use the ES-8's USB channels"
    XCTAssertEqual(StatusText.plain(usb), fixed)
    XCTAssertEqual(StatusText.plain("config.json: studio refused: " + usb, refused: usb), "config.json: setup refused: " + fixed)
    var b = running().bridge
    b.state = .error
    b.error = "config.json: studio refused: " + usb
    XCTAssertEqual(StatusText.instanceLine(b, refused: usb), "Error · config.json: setup refused: " + fixed)
    XCTAssertEqual(StatusText.plain("requestInputs: the inputs are switched off on the Device page"),
                   "requestInputs: the inputs are switched off in Rack › Audio and timing")
    var s = running()
    s.commandError = "requestInputs: the inputs are switched off on the Device page"
    XCTAssertEqual(Notices.list(for: s).first { $0.id == "command" }?.text,
                   "Command refused: requestInputs: the inputs are switched off in Rack › Audio and timing")
    XCTAssertEqual(StatusText.plain("on the Hardware page, use the ES-8's USB channels"),
                   "on the Hardware page, use the ES-8's USB channels", "only the engine's exact ending, after its colon")
  }
}
