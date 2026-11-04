import Foundation

/// Text the editor shows for the bridge's state, its counters and the timing line.
enum StatusText {
  /// "44.1 kHz", "48 kHz", "96 kHz"; "–" for 0 or less.
  static func sampleRate(_ hz: Double) -> String {
    guard hz.isFinite, hz > 0 else { return "–" }
    let khz = hz / 1000
    if khz == khz.rounded() { return String(format: "%.0f kHz", khz) }
    return String(format: "%.1f kHz", khz)
  }

  /// A counter: up to 9999 as is, then "12.3k", "1.23M", "4.56G".
  static func count(_ n: Int) -> String {
    let a = abs(n)
    let sign = n < 0 ? "-" : ""
    switch a {
    case ..<10_000: return "\(n)"
    case ..<1_000_000: return sign + String(format: "%.1fk", Double(a) / 1e3)
    case ..<1_000_000_000: return sign + String(format: "%.2fM", Double(a) / 1e6)
    default: return sign + String(format: "%.2fG", Double(a) / 1e9)
    }
  }

  /// "0.0 ms", "+1.5 ms", "-0.3 ms".
  static func trim(_ ms: Double) -> String {
    let r = (ms * 10).rounded() / 10
    if r == 0 { return "0.0 ms" }
    return String(format: "%+.1f ms", r)
  }

  /// The header's status pill text.
  static func statusLine(_ b: BridgeStatus) -> String {
    let device = b.device.isEmpty ? "no device" : b.device
    switch b.state {
    case .running:
      return "Running · \(device) · \(sampleRate(b.sampleRate)) · \(b.bufferFrames) frames"
    case .stopped:
      return b.error.isEmpty ? "Stopped · \(device)" : "Stopped · \(b.error)"
    case .lost:
      return b.error.isEmpty ? "Device lost · \(device)" : "Device lost · \(b.error)"
    case .error:
      return b.error.isEmpty ? "Error" : "Error · \(b.error)"
    case .unknown:
      return "Unknown state"
    }
  }

  /// The header pill's candidates, longest first (M4 fixes, R21): the pill shows the first that fits on one line
  /// (the last one wraps onto two lines when none does) and keeps `statusLine` as its tooltip. The last is the state
  /// alone ("Running"), except for a stopped, lost or failed bridge with a reason: that one is only the full line, so
  /// the reason is never hidden. No duplicates, order kept (the view identifies them by text): an error without a
  /// message is just ["Error"].
  static func pillLines(_ b: BridgeStatus) -> [String] {
    let full = statusLine(b)
    let candidates: [String]
    switch b.state {
    case .running:
      candidates = [full, "Running · \(sampleRate(b.sampleRate)) · \(b.bufferFrames) frames", "Running · \(b.bufferFrames) frames", "Running"]
    case .stopped: candidates = b.error.isEmpty ? [full, "Stopped"] : [full]
    case .lost: candidates = b.error.isEmpty ? [full, "Device lost"] : [full]
    case .error: candidates = b.error.isEmpty ? [full, "Error"] : [full]
    case .unknown: candidates = [full]
    }
    var seen = Set<String>()
    return candidates.filter { seen.insert($0).inserted }
  }

  /// The lines the header tries with the pill beside the page picker, one row each, longest first; when none fits,
  /// the picker comes first and the pill (`pillLines`) goes under it. The state word alone is never one of them: the
  /// stacked layout's full line says more.
  static func pillRowLines(_ b: BridgeStatus) -> [String] {
    let lines = pillLines(b)
    return lines.count > 1 ? Array(lines.dropLast()) : lines
  }

  /// The clock section's read-only line: "trim 0.0 ms · 512 frames at 44.1 kHz".
  static func timingLine(trimMs: Double, bridge b: BridgeStatus) -> String {
    let t = "trim \(trim(trimMs))"
    guard b.state == .running else { return "\(t) · device not running" }
    return "\(t) · \(b.bufferFrames) frames at \(sampleRate(b.sampleRate))"
  }

  /// The Device page's block line: "Live block 512 · device buffer 512 · last block 256 · offset 256". Information
  /// only: the plug-in stamps each block's offset from the IO cycle identity, so a host block above or below the
  /// device buffer is handled. "–" for a size not known yet (the host has not said, the device is not running, no
  /// block yet).
  static func blockLine(_ s: Snapshot) -> String {
    func n(_ v: Int) -> String { v > 0 ? "\(v)" : "–" }
    let buffer = s.bridge.state == .running ? n(s.bridge.bufferFrames) : "–"
    return "Live block \(n(s.hostBlockSize)) · device buffer \(buffer) · last block \(n(s.lastBlockFrames)) · offset \(s.lastCycleOffset)"
  }

  struct Counter: Equatable, Identifiable {
    let name: String
    let value: String
    /// A non-zero value that means lost or late output (or a restart the bridge asked for).
    let alarming: Bool
    var id: String { name }
  }

  /// The statistics table, in a fixed order. Problem counters (late, late anchors, dropped, bad cycles,
  /// push failures, zombies, rejected, refused, overloads) are alarming when non-zero; fenced is not (the leases
  /// refuse a few commands after every new grant, by design).
  static func counters(_ b: BridgeStatus) -> [Counter] {
    func problem(_ name: String, _ v: Int) -> Counter { Counter(name: name, value: count(v), alarming: v != 0) }
    func plain(_ name: String, _ v: String) -> Counter { Counter(name: name, value: v, alarming: false) }
    return [
      plain("clocks", count(b.clocks)),
      problem("late", b.late),
      problem("late anchors", b.lateAnchors),
      problem("dropped", b.dropped),
      problem("overloads", b.overloads),
      problem("bad cycles", b.badCycles),
      problem("push failures", b.pushFailures),
      problem("zombies", b.zombies),
      problem("rejected", b.rejected),
      problem("refused", b.refused),
      plain("fenced", count(b.fenced)),
      plain("evicted", count(b.evicted)),
      plain("rewinds", count(b.rewinds)),
      plain("instances", count(b.instances)),
      plain("generation", count(b.generation)),
      plain("cycles", count(b.cycles)),
      plain("render order", b.renderOrder),
    ]
  }
}

/// One line under the header, shown while its condition holds.
struct Notice: Equatable, Identifiable {
  enum Level: Equatable { case error, warning, info }
  enum Action: Equatable { case restartAudio }
  let level: Level
  let text: String
  let action: Action?
  /// A stable key per rule (for SwiftUI identity).
  let id: String
}

enum Notices {
  /// Every notice that applies to `s`, most severe first.
  static func list(for s: Snapshot) -> [Notice] {
    var out: [Notice] = []
    let b = s.bridge
    let device = b.device.isEmpty ? "the device" : b.device
    if s.instanceId == 0 {
      out.append(Notice(level: .error, text: "No free instance slot; reload the plug-in.", action: nil, id: "slot"))
    }
    if let e = s.commandError, !e.isEmpty {
      out.append(Notice(level: .error, text: "Command refused: \(e)", action: nil, id: "command"))
    }
    if b.state == .lost {
      out.append(Notice(level: .error, text: "\(device) was lost. Reconnect it, then press Restart audio.",
                        action: .restartAudio, id: "lost"))
    }
    if b.restartRequested {
      out.append(Notice(level: .warning, text: "The device's sample time went backwards; the audio restarts by itself.",
                        action: nil, id: "rewind"))
    }
    if b.renderOrder == BridgeStatus.beforeHost {
      out.append(Notice(level: .warning,
                        text: "RackBridge renders before Live in each cycle: loop resets land one buffer late. Press Restart audio.",
                        action: .restartAudio, id: "order"))
    }
    if sampleRateMismatch(s) {
      out.append(Notice(level: .warning,
                        text: "Live runs at \(hz(s.hostSampleRate)), \(device) at \(hz(b.sampleRate)), so Live is probably on another device. Sample-exact alignment needs Live on \(device).",
                        action: nil, id: "rate"))
    }
    if !b.warning.isEmpty {
      out.append(Notice(level: .warning, text: b.warning, action: nil, id: "bridgeWarning"))
    }
    if clockPending(s) {
      out.append(Notice(level: .info, text: "Clock ports chosen; the clock is not running yet (retrying)",
                        action: nil, id: "clockPending"))
    }
    return out
  }

  /// A heuristic for "Live is on another device": the host's rate differs from the device's while the bridge runs.
  /// It misses another device at the same rate (nothing in the plug-in API names the host's device).
  static func sampleRateMismatch(_ s: Snapshot) -> Bool {
    s.bridge.state == .running && s.hostSampleRate > 0 && s.bridge.sampleRate > 0
      && s.hostSampleRate != s.bridge.sampleRate
  }

  /// The Clock role has a port chosen, the device runs, none of the chosen ports is refused, but the renderer has
  /// not accepted its ClockPorts yet (the plug-in retries every half second until it does). A stopped or lost
  /// device and a refused port have lines of their own.
  static func clockPending(_ s: Snapshot) -> Bool {
    let chosen = ClockSignal.allCases.filter { s.instance.clock[$0] != nil }
    return s.instance.role == "clock" && s.bridge.state == .running && !chosen.isEmpty
      && !chosen.contains { s.portErrors[$0.rawValue] != nil } && !s.bridge.clockActive
  }

  private static func hz(_ v: Double) -> String {
    v == v.rounded() ? String(format: "%.0f Hz", v) : String(format: "%.1f Hz", v)
  }
}
