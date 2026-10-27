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
    s.bridge.clockOwner = 1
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

  func testAHealthyRunningInstanceHasNoNotices() {
    XCTAssertEqual(Notices.list(for: running()), [])
  }

  func testBlockSizeWarningRule() {
    var s = running()
    s.hostBlockSize = 1024
    XCTAssertTrue(Notices.blockSizeMismatch(s))
    XCTAssertEqual(Notices.list(for: s).map(\.id), ["block"])
    XCTAssertEqual(Notices.list(for: s).first?.level, .warning)
    s.hostBlockSize = 256
    XCTAssertTrue(Notices.blockSizeMismatch(s))
    s.hostBlockSize = 0   // the host has not said
    XCTAssertFalse(Notices.blockSizeMismatch(s))
    s.hostBlockSize = 1024
    s.bridge.state = .stopped
    XCTAssertFalse(Notices.blockSizeMismatch(s))
    s.bridge.state = .error
    XCTAssertFalse(Notices.blockSizeMismatch(s))
  }

  func testSampleRateWarningRule() {
    var s = running()
    s.hostSampleRate = 48000
    let n = Notices.list(for: s)
    XCTAssertEqual(n.map(\.id), ["rate"])
    XCTAssertEqual(n.first?.text,
                   "Live runs at 48000 Hz, Clarett 8Pre at 44100 Hz: Live is not on Clarett 8Pre. Set Live's audio device to Clarett 8Pre; the clock is not aligned otherwise.")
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

  func testOwnershipNotice() {
    var s = running()
    s.bridge.clockOwner = 4
    s.ports = [PortStatus(id: "es5.gate1", owner: PortOwner(instanceId: 4, label: "Drums", role: "clock", signal: "clock"))]
    XCTAssertEqual(Notices.otherClockOwner(s), "Drums")
    XCTAssertEqual(Notices.list(for: s).map(\.id), ["owner"])
    XCTAssertEqual(Notices.list(for: s).first?.level, .info)
    s.ports = []
    XCTAssertEqual(Notices.otherClockOwner(s), "instance 4")
    s.bridge.clockOwner = 0
    XCTAssertNil(Notices.otherClockOwner(s))
    s.bridge.clockOwner = 1
    XCTAssertNil(Notices.otherClockOwner(s))
  }

  func testErrorsAndWarningsInOrder() {
    var s = running()
    s.instanceId = 0
    s.commandError = "unknown command \"x\""
    s.bridge.state = .lost
    s.bridge.restartRequested = true
    s.bridge.warning = "silence not confirmed before stop"
    s.bridge.clockOwner = 3
    let n = Notices.list(for: s)
    XCTAssertEqual(n.map(\.id), ["slot", "command", "lost", "rewind", "bridgeWarning"])
    XCTAssertEqual(n[0].text, "No free instance slot; reload the plug-in.")
    XCTAssertEqual(n[1].text, "Command refused: unknown command \"x\"")
    XCTAssertEqual(n[2].action, .restartAudio)
    XCTAssertEqual(n[4].text, "silence not confirmed before stop")
  }
}
