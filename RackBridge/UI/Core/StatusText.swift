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

  /// Review of 0.2.1: the bridge's and the engine's diagnostics in the editor's words ("setup"), at display time only
  /// (the snapshot, the JSON and the engine keep them raw). Only a message the plug-in builds with a fixed frame is
  /// translated, recognised by that whole frame, and nothing interpolated into it (a label, a device name, a path, a
  /// port) is touched. Whether a name can reach each frame's anchor:
  /// - "config.json: studio refused: " + reason (bridge.mm): yes, a bridge message may start with a device name
  ///   ("<name> buffer too large…", bridge.mm 1992/2001), so it is translated only as text == prefix + `refused` (the
  ///   snapshot's own refused reason, a separate field);
  /// - "config: the studio has no device", "draftFromMigrated: the studio is not refused" (whole texts): no, no producer
  ///   emits a message that is a bare name;
  /// - "setOutputTrim: " + port + " is not a level output of this studio" (RackBridge.mm): the suffix follows the port,
  ///   which is one id without spaces; required so (another message ending that way is left as it is);
  /// - "not in this studio" (studio_table.cpp, a resolver's reason, delivered as its own field): only as the whole text;
  ///   the cross-device reason "on B; this instance plays on A" ends with a device name and is never touched. The port
  ///   claim "<port> — <reason>" (wants.h) is translated by `PortTable.errorLine`, which knows the port.
  static func plain(_ text: String, refused: String? = nil) -> String {
    pageNames(setupWords(text, refused: refused))
  }

  /// Instance and Rack, phase A: the fixed plug-in and engine texts that name a 0.2.1 page, by the place that has it now
  /// (the engine and the plug-in are not changed: design §2.5). Exact texts only: the engine's ES-8-over-USB refusal
  /// ends with ": on the Hardware page, use the ES-8's USB channels" (engine/src/studio.cpp:401-402, after the module's
  /// label), and RackBridge.mm's requestInputs refusal is one whole text.
  static func pageNames(_ text: String) -> String {
    let usb = ": on the Hardware page, use the ES-8's USB channels"
    if text.hasSuffix(usb) { return text.dropLast(usb.count) + ": in Rack › Edit setup, use the ES-8's USB channels" }
    if text == "requestInputs: the inputs are switched off on the Device page" {
      return "requestInputs: the inputs are switched off in Rack › Audio and timing"
    }
    return text
  }

  private static func setupWords(_ text: String, refused: String?) -> String {
    let refusedFrame = "config.json: studio refused: "
    if let r = refused, !r.isEmpty, text == refusedFrame + r { return "config.json: setup refused: " + r }
    if text == noDevice { return "no audio interface chosen yet" }   // Phase G: a new install, not a fault
    if text == "draftFromMigrated: the studio is not refused" { return "draftFromMigrated: the setup is not refused" }
    let trimPrefix = "setOutputTrim: ", trimSuffix = " is not a level output of this studio"
    if text.hasPrefix(trimPrefix), text.hasSuffix(trimSuffix), text.count > trimPrefix.count + trimSuffix.count {
      let port = text.dropFirst(trimPrefix.count).dropLast(trimSuffix.count)
      if !port.contains(where: \.isWhitespace) { return trimPrefix + port + " is not a level output of this setup" }
    }
    if text == "not in this studio" { return "not in this setup" }
    return text
  }

  /// "0.0 ms", "+1.5 ms", "-0.3 ms".
  static func trim(_ ms: Double) -> String {
    let r = (ms * 10).rounded() / 10
    if r == 0 { return "0.0 ms" }
    return String(format: "%+.1f ms", r)
  }

  /// A device's timing trim (Hardware page 0.2.1, 0.01 ms steps): "0.00 ms", "+1.50 ms", "-0.45 ms".
  static func deviceTrim(_ ms: Double) -> String {
    let r = (ms * 100).rounded() / 100
    if r == 0 { return "0.00 ms" }
    return String(format: "%+.2f ms", r)
  }

  /// The bridge's start refused for want of an interface in the setup (bridge.mm startLocked), as it reports it.
  static let noDevice = "config: the studio has no device"

  /// Phase G: the setup has no interface yet (a new install): the bridge's error with that one reason. The header says
  /// "Not set up" with a grey dot, not "Error" in red.
  static func notSetUp(_ b: BridgeStatus) -> Bool { b.state == .error && b.error == noDevice }

  /// The header's status pill text.
  static func statusLine(_ b: BridgeStatus, refused: String? = nil) -> String {
    if notSetUp(b) { return "Not set up · \(plain(b.error))" }
    let device = b.device.isEmpty ? "no device" : b.device
    var b = b
    b.error = plain(b.error, refused: refused)   // `refused`: the snapshot's studio.refused (the refusal's own frame)
    switch b.state {
    case .running:
      return "Running · \(device) · \(sampleRate(b.sampleRate)) · \(b.bufferFrames) frames"
    case .stopped:
      return b.error.isEmpty ? "Stopped · \(device)" : "Stopped · \(b.error)"
    case .lost:
      return genericLostReason(b.error) ? "Device lost · \(device)" : "Device lost · \(b.error)"
    case .error:
      return b.error.isEmpty ? "Error" : "Error · \(b.error)"
    case .unknown:
      return "Unknown state"
    }
  }

  /// A lost bridge's reason that says nothing beyond the label: empty, or the bridge's generic "device lost" (any case).
  private static func genericLostReason(_ reason: String) -> Bool {
    let r = reason.trimmingCharacters(in: .whitespacesAndNewlines).lowercased()
    return r.isEmpty || r == "device lost"
  }

  /// The header pill's candidates, longest first (M4 fixes, R21): the pill shows the first that fits on one line
  /// (the last one wraps onto two lines when none does) and keeps `statusLine` as its tooltip. The last is the state
  /// alone ("Running"), except for a stopped, lost or failed bridge with a reason: that one is only the full line, so
  /// the reason is never hidden. No duplicates, order kept (the view identifies them by text): an error without a
  /// message is just ["Error"].
  static func pillLines(_ b: BridgeStatus, refused: String? = nil) -> [String] {
    let full = statusLine(b, refused: refused)
    let candidates: [String]
    switch b.state {
    case .running:
      candidates = [full, "Running · \(sampleRate(b.sampleRate)) · \(b.bufferFrames) frames", "Running · \(b.bufferFrames) frames", "Running"]
    case .stopped: candidates = b.error.isEmpty ? [full, "Stopped"] : [full]
    case .lost: candidates = genericLostReason(plain(b.error, refused: refused)) ? [full, "Device lost"] : [full]
    case .error: candidates = b.error.isEmpty ? [full, "Error"] : [full]
    case .unknown: candidates = [full]
    }
    var seen = Set<String>()
    return candidates.filter { seen.insert($0).inserted }
  }

  /// The instance header's status (instance-and-rack §2.1): "Playing" while the bridge runs (the header draws the green
  /// dot beside it); in any other state today's whole line (`statusLine`: stopped, lost, error, with its reason).
  static func instanceLine(_ b: BridgeStatus, refused: String? = nil) -> String {
    b.state == .running ? "Playing" : statusLine(b, refused: refused)
  }

  /// The clock section's read-only line: "trim 0.0 ms · 512 frames at 44.1 kHz".
  static func timingLine(trimMs: Double, bridge b: BridgeStatus) -> String {
    let t = "trim \(trim(trimMs))"
    guard b.state == .running else { return "\(t) · device not running" }
    return "\(t) · \(b.bufferFrames) frames at \(sampleRate(b.sampleRate))"
  }

  /// Diagnostics' block line: "Live block 512 · device buffer 512 · last block 256 · offset 256". Information
  /// only: the plug-in stamps each block's offset from the IO cycle identity, so a host block above or below the
  /// device buffer is handled. "–" for a size not known yet (the host has not said, the device is not running, no
  /// block yet).
  static func blockLine(_ s: Snapshot) -> String {
    func n(_ v: Int) -> String { v > 0 ? "\(v)" : "–" }
    let buffer = s.bridge.state == .running ? n(s.bridge.bufferFrames) : "–"
    return "Live block \(n(s.hostBlockSize)) · device buffer \(buffer) · last block \(n(s.lastBlockFrames)) · offset \(s.lastCycleOffset)"
  }

  /// Diagnostics' timing lines while the engine is foreign (v8, review F9 and F1: Gate D's real-Live part reads
  /// them): `aligned` under the bridge's status, `timeline` and `counters` under the counters. Nil when the engine runs on
  /// Live's device.
  struct Timing: Equatable {
    /// "Devices aligned 1.3 ms after Live's audio · Δ 1.2 ms · up to 16 Live blocks held · ES-8 buffer 64 frames"
    /// (`bridge.commonDelayMs`, `deltaMs`, `liveBlocksHeld`, the engine's device and buffer; one decimal).
    let aligned: String
    /// "Live timeline: locked 1×, lost 0×, at most 2 blocks per Live cycle", then " · held: dropout" while the timeline
    /// is held and (v9.12) " · cut 1×, fenced 2×" while either count is above 0.
    let timeline: String
    /// T16-1: what a user reports about an interface's timing, one line: the losses by reason with the last one, the
    /// losses a break of Live's device corroborated, and the filters' outliers when the snapshot has them:
    /// "Losses: dropout 1 (last dropout) · Live breaks 1 · destination breaks 1 · outliers: Live 37 (3 over 1 ms), ES-8 4"
    /// (Task 15c: the destination breaks are the cut record's eligible events, breaks of the engine's own device that cut).
    let counters: String
  }

  /// FrameLock's loss reasons in the order the plug-in names them (frameLockUnlockName).
  private static func lossReasons(_ l: TimelineStatus.LossesBy) -> [(String, Int)] {
    [("no record", l.noRecord), ("new timeline", l.newTimeline), ("rewind", l.rewind), ("stale", l.stale),
     ("dropout", l.dropout), ("mismatch", l.mismatch)]
  }

  private static func ms(_ v: Double) -> String { String(format: "%.1f", v.isFinite ? v : 0) }

  static func timing(_ b: BridgeStatus, _ t: TimelineStatus) -> Timing? {
    guard b.foreign else { return nil }
    let buffer = b.device.isEmpty ? "buffer \(b.bufferFrames) frames" : "\(b.device) buffer \(b.bufferFrames) frames"
    let aligned = "Devices aligned \(ms(b.commonDelayMs)) ms after Live's audio · Δ \(ms(b.deltaMs)) ms · up to \(count(b.liveBlocksHeld)) Live blocks held · \(buffer)"
    var line = "Live timeline: locked \(count(t.locks))×, lost \(count(t.losses))×, at most \(count(t.maxBlocksPerCycle)) blocks per Live cycle"
    if t.held {
      // v9.1: "no record" in the tap's first second after a start is waiting, not a fault; with the tap's error (T16-1:
      // a line of its own, `deviceLines`), the timing stopped.
      let why = t.reason == "no record" ? (b.liveError.isEmpty ? "waiting for Live's timeline" : "Live's timing stopped") : t.reason
      line += " · held: \(why)"
    }
    if b.cuts > 0 || b.cutFenced > 0 { line += " · cut \(count(b.cuts))×, fenced \(count(b.cutFenced))×" }
    let by = lossReasons(t.lossesBy).filter { $0.1 > 0 }.sorted { $0.1 > $1.1 }   // stable: ties keep the plug-in's order
    var counters = by.isEmpty && t.losses == 0 ? "No losses"
      : "Losses: " + (by.isEmpty ? count(t.losses) : by.map { "\($0.0) \(count($0.1))" }.joined(separator: ", "))
        + (t.lastLoss == "none" || t.lastLoss.isEmpty ? "" : " (last \(t.lastLoss))")
    counters += " · Live breaks \(count(t.liveBreaks)) · destination breaks \(count(b.cutRecord.events))"
    if let f = t.filter {
      counters += " · outliers: Live \(count(f.liveOutliers)) (\(count(f.liveLargeOutliers)) over 1 ms), \(b.device.isEmpty ? "device" : b.device) \(count(f.deviceOutliers))"
    }
    return Timing(aligned: aligned, timeline: line, counters: counters)
  }

  /// M7 Task 15c (GD-3): Diagnostics' line under the counters: the newest restart attempt and its cause,
  /// "last restart: buffer, ES-8, 128 -> 256; started" (the detail's "buffer " dropped when it repeats the cause); nil
  /// when none is recorded.
  static func lastRestart(_ b: BridgeStatus) -> String? {
    guard let r = b.restarts.last else { return nil }
    var detail = r.detail
    if detail.hasPrefix(r.cause + " ") { detail = String(detail.dropFirst(r.cause.count + 1)) }
    let parts = [r.cause, r.device, detail].filter { !$0.isEmpty }
    return "last restart: " + parts.joined(separator: ", ") + (r.result.isEmpty ? "" : "; \(r.result)")
  }

  /// T16-1: Diagnostics' "Live" row. While the engine is foreign: Live's device, its rate and buffer from the timing
  /// tap ("Clarett 8Pre · 48 kHz · 256 frames"; "rate unknown" while the tap does not run). Otherwise Live plays on the
  /// engine's device or the engine is stopped: Live's device as configured and the host's rate. "–" when nothing is known.
  static func liveRow(_ s: Snapshot) -> String {
    let b = s.bridge
    if b.foreign {
      let device = b.liveDevice.isEmpty ? "Live's device" : b.liveDevice
      guard b.liveRate > 0 else { return "\(device) · rate unknown" }
      return b.liveBufferFrames > 0 ? "\(device) · \(sampleRate(b.liveRate)) · \(b.liveBufferFrames) frames" : "\(device) · \(sampleRate(b.liveRate))"
    }
    let rate = s.hostSampleRate > 0 ? sampleRate(s.hostSampleRate) : nil
    let parts = [b.liveDevice.isEmpty ? nil : b.liveDevice, rate].compactMap { $0 }
    return parts.isEmpty ? "–" : parts.joined(separator: " · ")
  }

  /// T16-1 (design §8.4, Task 15b): Diagnostics' lines under the Live row, in any state, each while the bridge
  /// reports it: the modules' stream-latency residuals (shown, not compensated), the engine device's notices (a buffer
  /// size not applied on Live's device, a drift-corrected sub-device) and why Live's timeline is unknown (the tap failed).
  static func deviceLines(_ b: BridgeStatus) -> [PanelLine] {
    b.residuals.map { PanelLine(text: "Latency residual: \($0)", tone: .secondary) }
      + b.deviceNotices.map { PanelLine(text: $0, tone: .warning) }
      + (b.liveError.isEmpty ? [] : [PanelLine(text: plain(b.liveError), tone: .error)])
  }

  /// v9.12 (T15-1): the note under the inputs' meters while they are read and the device left one out:
  /// "Left out: ES-8 in 2: device input 100 does not exist"; nil otherwise.
  static func inputsSkipped(_ i: InputsStatus) -> String? {
    guard i.on, let s = i.skipped, !s.isEmpty else { return nil }
    return "Left out: \(s)"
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
  /// A notice's one button (instance-and-rack §4.2): Restart audio, or Show, which opens the place where the problem is
  /// fixed (`RackBridgeState.show`).
  enum Action: Equatable {
    case restartAudio
    case show(Place)
  }
  let level: Level
  let text: String
  let action: Action?
  /// A stable key per rule (for SwiftUI identity).
  let id: String
}

enum Notices {
  /// Every notice that applies to `s`, in a fixed order: no slot, the rack's problem (`RackProblem`: at
  /// most one of refused, lost, offline, no interface, stopped: the reason nothing plays, read before a long command
  /// refusal), a refused command, the rewind, Live elsewhere or the render order, the
  /// rates, the bridge's warning, the clock pending. A notice has at most one action (design §4.2). `rack`: the rack
  /// header's list, whose problem notice carries its reason (`RackProblem.notice`).
  static func list(for s: Snapshot, rack: Bool = false, place: Place? = nil, visibleRows: Set<String> = []) -> [Notice] {
    // A Show that would show nothing new keeps its text and loses its button (`dropShowHere`).
    return dropShowHere(raw(for: s, rack: rack), place: place, visibleRows: visibleRows)
  }

  /// `list` without the filter on the current place.
  private static func raw(for s: Snapshot, rack: Bool) -> [Notice] {
    var out: [Notice] = []
    let b = s.bridge
    let device = b.device.isEmpty ? "the device" : b.device
    if s.instanceId == 0 {
      out.append(Notice(level: .error, text: "No free instance slot; reload the plug-in.", action: nil, id: "slot"))
    }
    if let p = RackProblem(s) { out.append(p.notice(rack: rack)) }
    if let e = s.commandError, !e.isEmpty {
      out.append(Notice(level: .error, text: "Command refused: \(StatusText.plain(e))", action: nil, id: "command"))
    }
    if b.restartRequested {
      out.append(Notice(level: .warning, text: "The device's sample time went backwards; the audio restarts by itself.",
                        action: nil, id: "rewind"))
    }
    if liveElsewhere(s) {
      // Gate F fixes (M2, Note 1): Restart audio cannot cure this one (in place of the render-order notice it causes).
      // Confirmation #2: the facts and the cure, no verdict: an offline render at another rate, or a rate change in
      // progress, gives the same mismatch on one device (the snapshot carries no offline flag to tell them apart).
      // Phase E: Show opens Edit setup at Live plays on (design §4.2).
      out.append(Notice(level: .warning,
                        text: "Live runs at \(StatusText.sampleRate(s.hostSampleRate)), \(device) at "
                          + "\(StatusText.sampleRate(b.sampleRate)). If Live plays on another interface, choose it under "
                          + "“Live plays on”.",
                        action: .show(.setup(focus: .livePlaysOn)), id: "liveElsewhere"))
    } else if b.renderOrder == BridgeStatus.beforeHost {
      // Review #4: the same symptom when Live plays on another device at the same rate, which nothing here can tell.
      out.append(Notice(level: .warning,
                        text: "RackBridge renders before Live in each cycle: loop resets land one buffer late. Press Restart "
                          + "audio, or, if Live plays on another interface, choose it in Rack › Edit setup › Live plays on.",
                        action: .restartAudio, id: "order"))
    }
    if sampleRateMismatch(s) {
      // M7 (schema 7): Live on another device is supported (a foreign engine); the rates are information.
      let live = b.liveRate > 0 ? b.liveRate : s.hostSampleRate
      out.append(Notice(level: .info,
                        text: "Live's device runs at \(StatusText.sampleRate(live)), \(device) at \(StatusText.sampleRate(b.sampleRate))",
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

  /// The notices with the action of each Show that would show nothing new removed (the text, level and id stay): a Show
  /// to the page the editor is on is useful only to bring its row into view, so it goes when the notice names no row there
  /// or its row (`Place.rowInPlace`) is on screen now (`visibleRows`, the page's rows as the view reports them); a row
  /// off screen keeps its Show, which scrolls to the row and flashes it. Any other place: unchanged.
  static func dropShowHere(_ notices: [Notice], place: Place?, visibleRows: Set<String> = []) -> [Notice] {
    guard let place else { return notices }
    return notices.map { n in
      guard case .show(let target)? = n.action, place.isSamePage(as: target) else { return n }
      if let row = place.rowInPlace(for: target), !visibleRows.contains(row) { return n }
      return Notice(level: n.level, text: n.text, action: nil, id: n.id)
    }
  }

  /// The instance's interface as the applied setup records it (`studio.devices`, the record of `instanceDevice`; the first
  /// of an id, as on the overview), when its status is "offline" (RackBridge.mm: the record resolves to no connected
  /// device): its name, else its id; nil otherwise.
  static func offlineInterface(_ s: Snapshot) -> String? {
    guard let d = s.studio.devices.first(where: { $0.id == s.instanceDevice }), d.status == "offline" else { return nil }
    return d.name.isEmpty ? d.id : d.name
  }

  /// Gate F fixes (M2, Note 1; review #4): the engine runs on Live's device as the studio records it (not foreign), yet
  /// Live's rate differs from the device's: one device runs at one rate, so Live plays on another. Block sizes are no
  /// evidence (a host's maximum above the buffer, split blocks, an offline render's 4096 on one device): equal rates leave
  /// the render-order notice, which names both cures. An offline render at another rate than the device's, or a rate change
  /// in progress, gives the same mismatch on one device (the snapshot carries no offline flag), so the notice states the
  /// rates and the cure without asserting the device.
  static func liveElsewhere(_ s: Snapshot) -> Bool {
    let b = s.bridge
    return b.state == .running && !b.foreign && s.hostSampleRate > 0 && b.sampleRate > 0 && s.hostSampleRate != b.sampleRate
  }

  /// M7: the engine is foreign (Live on another device: `bridge.foreign`) and Live's device runs at another rate than the
  /// engine's (Live's device's rate while the tap runs, else the host's). Nothing otherwise: on Live's own device the
  /// rates agree, and the old "probably on another device" guess is gone.
  static func sampleRateMismatch(_ s: Snapshot) -> Bool {
    let live = s.bridge.liveRate > 0 ? s.bridge.liveRate : s.hostSampleRate
    return s.bridge.foreign && s.bridge.state == .running && live > 0 && s.bridge.sampleRate > 0 && live != s.bridge.sampleRate
  }

  /// The Clock role has a port chosen, the device runs, none of the chosen ports is refused, but the renderer has
  /// not accepted its ClockPorts yet (the plug-in retries every half second until it does). A stopped or lost
  /// device and a refused port have lines of their own.
  static func clockPending(_ s: Snapshot) -> Bool {
    let chosen = ClockSignal.allCases.filter { s.instance.clock[$0] != nil }
    return s.instance.role == "clock" && s.bridge.state == .running && !chosen.isEmpty
      && !chosen.contains { s.portErrors[$0.rawValue] != nil } && !s.bridge.clockActive
  }
}

/// The header's last line when the cut leaves notices out: "and N more", no button, secondary style; the left-out notices'
/// texts are its tooltip and its accessibility label. Computed by the model from the notices alone (`Notices.hint`).
struct NoticeHint: Equatable {
  let leftOut: [Notice]
  var count: Int { leftOut.count }
  var text: String { "and \(count) more" }
  var tooltip: String { leftOut.map(\.text).joined(separator: "\n") }
  var accessibilityLabel: String { "\(text): " + leftOut.map(\.text).joined(separator: " ") }
}

extension Notices {
  /// The "and N more" line for `notices` in a list of at most `maxHeight` pt (`NoticeList`), nil when every notice fits at
  /// its one-line height. Needs no layout pass: which rows the cut leaves out does not depend on the width
  /// (`NoticeFit.leftOut`), and `NoticeStack` shows the line only when its own measures leave out as many rows.
  static func hint(for notices: [Notice], maxHeight: Double, spacing: Double) -> NoticeHint? {
    let out = NoticeFit.leftOut(keeps: notices.map { $0.action != nil }, maxHeight: maxHeight, spacing: spacing)
    return out.isEmpty ? nil : NoticeHint(leftOut: out.map { notices[$0] })
  }
}

/// Why the rack does not play (instance-and-rack §4.2, phase E), the first that applies of: the setup in config.json
/// refused (the bridge never starts a refused setup: bridge.mm startLocked), the interface lost while playing, the
/// instance's interface not connected, the audio stopped or failed; nil while it plays or before its state is known.
/// One source for the header's notice (`notice`), the overview's recovery line (`RackOverview.recovery`) and Edit setup's
/// numbered lines (`SetupSteps`), so they never disagree.
enum RackProblem: Equatable {
  /// `studio.refused`, the reader's reason.
  case refused(String)
  /// `bridge.state` lost; the bridge's device ("the device" when it names none).
  case lost(device: String)
  /// The instance's interface not connected (`Notices.offlineInterface`); its name.
  case offline(interface: String)
  /// The bridge stopped and the applied setup has no record of the instance's interface (`instanceDevice`): nothing to
  /// start (the bridge's "config: the setup has no device", bridge.mm startLocked).
  case noInterface
  /// The bridge stopped or failed on its start error for a missing interface ("'X' is not connected", "device 'X' not
  /// found": `missingInterfaceError`), though the instance's interface is connected now (the cable went back in after the
  /// failed Restart audio): only Restart audio is left to do. Its name as the other notices show it.
  case reconnected(interface: String)
  /// `bridge.state` stopped or error, none of the above; `failed`: error; `reason`: the bridge's error in the editor's
  /// words (`StatusText.plain`), "" when it gives none.
  case stopped(failed: Bool, reason: String)

  init?(_ s: Snapshot) {
    let b = s.bridge
    if let r = s.studio.refused { self = .refused(r) }
    else if b.state == .lost { self = .lost(device: b.device.isEmpty ? "the device" : b.device) }
    else if let name = Notices.offlineInterface(s) { self = .offline(interface: name) }
    else if b.state == .stopped || b.state == .error {
      if let d = s.studio.devices.first(where: { $0.id == s.instanceDevice }) {
        if RackProblem.missingInterfaceError(b.error) { self = .reconnected(interface: d.name.isEmpty ? d.id : d.name) }
        else { self = .stopped(failed: b.state == .error, reason: StatusText.plain(b.error, refused: s.studio.refused)) }
      } else { self = .noInterface }
    }
    else { return nil }
  }

  /// The bridge's start error for a missing interface, as it says it (bridge.mm): "'<name>' is not connected" or
  /// "device '<name>' not found". Matched on the raw error; Live's own "Live's device '…' is not connected" is not it.
  static func missingInterfaceError(_ error: String) -> Bool {
    (error.hasPrefix("'") && error.hasSuffix("' is not connected") && error.count >= "'' is not connected".count)   // the empty-name frame included
      || (error.hasPrefix("device '") && error.hasSuffix("' not found"))
  }

  /// The place a Show leads to: Edit setup at the refused setup's reason (its Start from a working setup under it), at
  /// the Audio interface (Change…, or its Add rows when the setup has no interface), Audio and timing at Playing now
  /// (each interface's state, Restart audio); nil for a lost interface, whose button is Restart audio (as 0.2.1).
  var place: Place? {
    switch self {
    case .refused: return .setup(focus: .refused)
    case .lost, .reconnected: return nil
    case .offline, .noInterface: return .setup(focus: .audioInterface)
    case .stopped: return .audio(focus: .playing)
    }
  }

  /// The header's notice. On the rack level (`rack`) the refused setup's reason and the stopped interface's error are in
  /// the text, since the rack header has no status line (cut short at the list's height, its tooltip has it whole); on
  /// the instance level they are left out, since the status line beside it shows them ("Stopped · …").
  func notice(rack: Bool) -> Notice {
    let show = place.map(Notice.Action.show)
    switch self {
    case .refused(let reason):
      return Notice(level: .error,
                    text: rack ? "The setup in config.json was refused: \(StatusText.pageNames(reason)). Nothing plays until a "
                      + "working setup is applied." : "The setup in config.json was refused; nothing plays until a working setup "
                      + "is applied.",
                    action: show, id: "refused")
    case .lost(let device):
      return Notice(level: .error, text: "Reconnect \(device), then press Restart audio.",
                    action: .restartAudio, id: "lost")
    case .reconnected(let name):
      return Notice(level: .warning, text: "\(name) is connected again. Press Restart audio.", action: .restartAudio, id: "reconnected")
    case .offline(let name):
      // Design §2.4: the first use (the default setup's interface is not here) and an unplugged cable alike.
      return Notice(level: .warning, text: "The saved setup plays on \(name), which is not connected. Plug it in, or choose another interface.",
                    action: show, id: "offline")
    case .noInterface:
      // Phase G: a new install's first notice (its setup starts empty), so a warning, not an error.
      return Notice(level: .warning, text: "No audio interface is chosen yet, so nothing plays. Choose the one RackBridge plays on.",
                    action: show, id: "noInterface")
    case .stopped(let failed, let reason):
      return Notice(level: failed ? .error : .warning,
                    text: rack && !reason.isEmpty ? "The audio interface is not running: \(reason)"
                      : "The audio interface is not running, so nothing plays.",
                    action: show, id: "stopped")
    }
  }
}
