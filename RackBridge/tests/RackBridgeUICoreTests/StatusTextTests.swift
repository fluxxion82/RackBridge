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

  /// The header tries one row (pill beside the page picker) per line, longest first; the bare state word is never
  /// one of them (the stacked layout shows the full line under the picker instead).
  func testPillRowLines() {
    var b = BridgeStatus()
    b.state = .running
    b.device = "Clarett 8Pre"
    b.sampleRate = 44100
    b.bufferFrames = 512
    XCTAssertEqual(StatusText.pillRowLines(b), ["Running · Clarett 8Pre · 44.1 kHz · 512 frames",
                                                "Running · 44.1 kHz · 512 frames", "Running · 512 frames"])
    b.state = .stopped
    XCTAssertEqual(StatusText.pillRowLines(b), ["Stopped · Clarett 8Pre"])
    b.error = "device 'Clarett' not found"
    b.state = .error
    XCTAssertEqual(StatusText.pillRowLines(b), ["Error · device 'Clarett' not found"])
    b.error = ""
    XCTAssertEqual(StatusText.pillRowLines(b), ["Error"])
    b.state = .unknown
    XCTAssertEqual(StatusText.pillRowLines(b), ["Unknown state"])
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

  func testSampleRateWarningRule() {
    var s = running()
    s.hostSampleRate = 48000
    let n = Notices.list(for: s)
    XCTAssertEqual(n.map(\.id), ["rate"])
    XCTAssertEqual(n.first?.text,
                   "Live runs at 48000 Hz, Clarett 8Pre at 44100 Hz, so Live is probably on another device. Sample-exact alignment needs Live on Clarett 8Pre.")
    s.bridge.state = .stopped
    XCTAssertFalse(Notices.sampleRateMismatch(s))
  }

  func testRenderOrderBeforeHostAsksForARestart() {
    var s = running()
    s.bridge.renderOrder = BridgeStatus.beforeHost
    let n = Notices.list(for: s)
    XCTAssertEqual(n.map(\.id), ["order"])
    XCTAssertEqual(n.first?.action, .restartAudio)
    XCTAssertTrue(n.first!.text.contains("Press Restart audio"))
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
    XCTAssertEqual(n.map(\.id), ["slot", "command", "lost", "rewind", "bridgeWarning"])
    XCTAssertEqual(n[0].text, "No free instance slot; reload the plug-in.")
    XCTAssertEqual(n[1].text, "Command refused: unknown command \"x\"")
    XCTAssertEqual(n[2].action, .restartAudio)
    XCTAssertEqual(n[4].text, "silence not confirmed before stop")
  }
}
