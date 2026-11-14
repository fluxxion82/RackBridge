import Foundation

/// Rack › Audio and timing (instance-and-rack §2.2), in two groups that say which configuration they act on.
/// - Playing now, the applied setup (`studio.json`, `studio.devices`, the bridge; these act at once): each interface's
///   state with rate and buffer (`HardwarePage.statusLine`, the start error under one not connected); the alignment
///   lines (`StatusText.timing`, `StatusText.deviceLines`). The process-wide timing trim (`setTrimMs`, Apply timing trim)
///   is the view's, shown in every configuration: the bridge adds it to every command (`bridge.mm` startTrimFrames,
///   `io_core.cpp`'s due sample), Live on its interface or not; for a module on an interface Live does not play on, the
///   timing trim of that output interface is added to it (`alignLocked`'s delta for the engine's device).
/// - Part of the setup, this editor's draft (`HardwarePage`; these take effect with Apply setup): per interface of the
///   draft its buffer and its timing trim for Live on another interface (greyed while the draft has Live on that
///   interface, as 0.2.1's Advanced did), each row saying when it differs from the applied value; and, while the draft's
///   Live plays on differs from the applied one, which trim applies after Apply setup.
/// The inputs' switch and Restart audio are the view's (`InputsModel`, `EditorCommand.restart`).
struct AudioTiming: Equatable {
  struct Interface: Equatable, Identifiable {
    let id: String
    let name: String
    /// "running · 48 kHz · 128", `notConnected`, the error, "stopped".
    let status: String
    let tone: PanelLine.Tone
    /// The bridge's start error under an interface that is not connected.
    let startError: String?
  }

  /// One interface of the draft: its timing trim (Live on another interface) and its buffer.
  struct SetupRow: Equatable, Identifiable {
    let id: String
    let name: String
    /// Several interfaces in the draft: each block is headed by its interface's name.
    let named: Bool
    /// The draft has Live on this interface: its trim has no effect then (greyed, with `HardwareInfo.timingTrimNoEffect`).
    let trimInert: Bool
    /// The row differs from the applied value (`changed` is shown under it).
    let trimChanged: Bool
    let bufferChanged: Bool
  }

  /// The applied setup's interfaces.
  let interfaces: [Interface]
  /// "Devices aligned 1.3 ms after Live's audio · …" while the engine runs on another interface than Live's.
  let aligned: String?
  /// The latency residuals, the interface's notices, why Live's timeline is unknown.
  let lines: [PanelLine]
  let rows: [SetupRow]
  /// While the draft's Live plays on differs from the applied one: which trim applies after Apply setup.
  let liveChange: String?

  static let changed = "changed: applies with Apply setup"
  /// Under Playing now's timing trim: what it shifts, and how the trim of the interface a module plays on adds to it.
  static let playingTrimLine = "Shifts everything RackBridge plays against Live's audio, in 0.1 ms steps, whichever interface "
    + "Live plays on. A module on an interface Live does not play on also gets that interface's timing trim (Part of the "
    + "setup)."
  /// Edit setup's "not connected" line names its Change… button; here the place that has it.
  static let notConnected = "not connected: plug it in, or choose another in Rack › Edit setup"
  /// Design §2.3: no conflict state for buffers and timing trims; the page states today's rule.
  static let rule = "A row you have not changed follows the applied setup, also one another RackBridge applies; a row you "
    + "changed keeps your value and wins at Apply setup."

  init(_ page: HardwarePage, _ s: Snapshot) {
    let applied = HardwareDraft.decode(s.studio.json)
    let detected = HardwarePage.detected(s)
    // A readable refused setup can repeat a device id: one record per id (the first), so no two rows share an id.
    interfaces = AudioTiming.firstPerId(applied.devices).map { d in
      let status = HardwarePage.statusLine(d, s)
      let tone: PanelLine.Tone = status.hasPrefix("running") || status == "stopped" ? .secondary
        : status == HardwarePage.notConnected ? .warning : .error
      return Interface(id: d.id, name: d.name.isEmpty ? d.id : d.name,
                       status: status == HardwarePage.notConnected ? AudioTiming.notConnected : status, tone: tone,
                       startError: HardwarePage.startError(d, s))
    }
    aligned = StatusText.timing(s.bridge, s.timeline)?.aligned
    lines = StatusText.deviceLines(s.bridge)
    let draft = page.draft
    let drafted = AudioTiming.firstPerId(draft.devices)
    rows = drafted.map { d in
      SetupRow(id: d.id, name: d.name, named: drafted.count > 1,
               trimInert: AudioTiming.livePlaysOn(d, draft, detected: detected),
               trimChanged: page.deviceTrim(d.id, s) != (s.config.deviceTrimMs[d.id] ?? 0),
               bufferChanged: page.bufferFrames(d.id, s) != s.config.deviceBufferFrames[d.id])
    }
    let was = applied.liveDevice, now = draft.liveDevice
    if was.uid == now.uid && was.name == now.name {
      liveChange = nil
    } else {
      // Codex, plan confirmation: the bridge adds an interface's trim to the commands of the modules on that output
      // interface while Live plays on another one (`alignLocked`, per engine device), so the line names the interfaces
      // whose trim is added and the one whose trim is not, in every configuration (one or several interfaces).
      let named = { (r: SetupRow) in r.name.isEmpty ? r.id : r.name }
      let inert = rows.filter(\.trimInert).map(named), used = rows.filter { !$0.trimInert }.map(named)
      let live = inert.first ?? AudioTiming.liveName(draft, detected: detected)
      var text = "After Apply setup Live plays on \(live): "
      if used.isEmpty {
        text += "only the timing trim under Playing now applies" + (inert.isEmpty ? "." : "; \(AudioTiming.list(inert))'s below has no effect.")
      } else {
        if !inert.isEmpty { text += "\(AudioTiming.list(inert))'s timing trim below has no effect; " }
        text += used.count == 1
          ? "for the modules on \(used[0]), \(used[0])'s timing trim below is added to the one under Playing now."
          : "for the modules on each of \(AudioTiming.list(used)), that interface's timing trim below is added to the one "
            + "under Playing now."
      }
      liveChange = text
    }
  }

  /// The records with their first occurrence of each device id only (the draft itself is left as it is).
  static func firstPerId(_ devices: [DraftDevice]) -> [DraftDevice] {
    var seen = Set<String>()
    return devices.filter { seen.insert($0.id).inserted }
  }

  /// `HardwareDraft.livePlaysOn`, and also a Live record that is the very record of this interface (same UID, or no UIDs
  /// and the same name) when it is not connected: after Apply setup it is the output interface's own record, so Live
  /// plays on that interface (e.g. the draft removed the current interface and chose the one that remains, unplugged).
  static func livePlaysOn(_ d: DraftDevice, _ draft: HardwareDraft, detected: [DetectedDevice]) -> Bool {
    if draft.livePlaysOn(d.id, detected: detected) { return true }
    let live = draft.liveDevice
    if live.uid.isEmpty && live.name.isEmpty { return false }
    if !live.uid.isEmpty || !d.uid.isEmpty { return live.uid == d.uid }
    return live.name.lowercased() == d.name.lowercased()
  }

  /// "A", "A and B", "A, B and C".
  static func list(_ names: [String]) -> String {
    names.count < 2 ? names.joined() : names.dropLast().joined(separator: ", ") + " and " + names.last!
  }

  /// The interface a Live record names: its name; a record with a UID only (a valid record, config.cpp) by the detected
  /// device with that UID, else the UID itself; the empty record ("The same interface") by the interface it implies.
  static func liveName(_ draft: HardwareDraft, detected: [DetectedDevice]) -> String {
    let live = draft.liveDevice
    if !live.name.isEmpty { return live.name }
    if !live.uid.isEmpty { return detected.first { $0.uid == live.uid }?.name ?? live.uid }
    return draft.impliedLiveDevice()?.name ?? draft.liveDefaultLabel
  }
}
