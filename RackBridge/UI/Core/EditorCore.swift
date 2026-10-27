import Foundation

/// The editor's logic as a value: the last snapshot, the drafts, and the busy state of a command that restarts the
/// audio device. `RackBridgeState` (UI/, main thread) owns one, calls a method per event with the current time and
/// carries out the `Effect`s it returns, in order, after storing the new value (an effect may re-enter: a sent
/// command's answering snapshot arrives inside the send).
///
/// Busy: `SendArbitraryMsgFromUI` calls the plug-in's `OnMessage` synchronously, a restarting command blocks the
/// plug-in's main thread (and this editor) for up to about 600 ms, and the snapshot that answers it is pushed inside
/// that call. So `send` raises `busy` and asks for a tick `sendDelay` later (the busy panel is drawn meanwhile); the
/// tick sends the command. Snapshots inside that window are the periodic ones and leave `busy` alone; the first
/// payload after the send is the answer and clears it. Should none come, the tick `busyTimeout` after the send
/// clears it and asks for a snapshot.
struct EditorCore: Equatable {
  /// Between raising the busy state and sending the command.
  static let sendDelay: TimeInterval = 0.05
  /// After the send, how long the editor waits for an answering snapshot.
  static let busyTimeout: TimeInterval = 3

  struct Busy: Equatable {
    let serial: Int
    let command: EditorCommand
    let raisedAt: Date
    /// When the command went out; nil during the `sendDelay` window.
    var sentAt: Date?
    var text: String { command.busyText }
  }

  enum Effect: Equatable {
    /// Send this command to the plug-in now (`kMsgTagCommand`).
    case send(EditorCommand)
    /// Call `tick(serial:now:)` with `serial` after `after` seconds.
    case schedule(serial: Int, after: TimeInterval)
    /// Ask the plug-in for a snapshot (`kMsgTagRequestSnapshot`).
    case requestSnapshot
    /// Write this to the log (a snapshot that could not be read; once per distinct error).
    case log(String)
  }

  /// The last snapshot that decoded; nil until the first one arrives.
  private(set) var snapshot: Snapshot?
  /// Why the last payload could not be read; nil after a good one. While set, the editor takes no input (the
  /// snapshot shown is stale).
  private(set) var decodeError: String?
  private(set) var busy: Busy?
  /// The label being typed, not yet sent; nil while the field shows the snapshot's label.
  var labelDraft: String?
  /// The trim being dialled in, not yet applied (each apply restarts the audio device); nil = the config's value.
  var trimDraft: Double? {
    didSet { if let t = trimDraft { trimDraft = TrimMs.clamped(t) } }
  }
  private var lastSerial = 0

  init() {}

  /// The header and the pages take input: a current snapshot is shown and no restart runs.
  var editable: Bool { snapshot != nil && decodeError == nil && busy == nil }

  /// The trim the stepper shows: the draft, else the config's.
  var trimShown: Double { trimDraft ?? snapshot?.config.trimMs ?? 0 }

  // MARK: - From the plug-in

  /// A `kMsgTagSnapshot` payload.
  mutating func receive(_ data: Data) -> [Effect] {
    var effects: [Effect] = []
    do {
      let s = try Snapshot.decode(data)
      if s != snapshot { snapshot = s }
      decodeError = nil
    } catch {
      let text = (error as? SnapshotError)?.description ?? "the snapshot could not be read: \(error)"
      if text != decodeError { effects.append(.log("RackBridge editor: \(text)")) }
      decodeError = text
    }
    // After the send, any payload is the answer (an unreadable one too: the plug-in is no longer blocked).
    if busy?.sentAt != nil { busy = nil }
    return effects
  }

  /// A scheduled tick (`Effect.schedule`). A tick for an earlier busy state does nothing; one that fires early
  /// asks again for the rest.
  mutating func tick(serial: Int, now: Date) -> [Effect] {
    guard var b = busy, b.serial == serial else { return [] }
    if let sent = b.sentAt {
      let due = sent.addingTimeInterval(Self.busyTimeout)
      if now < due { return [.schedule(serial: serial, after: due.timeIntervalSince(now))] }
      busy = nil
      return [.requestSnapshot]
    }
    let due = b.raisedAt.addingTimeInterval(Self.sendDelay)
    if now < due { return [.schedule(serial: serial, after: due.timeIntervalSince(now))] }
    b.sentAt = now
    busy = b
    return [.send(b.command), .schedule(serial: serial, after: Self.busyTimeout)]
  }

  // MARK: - From the user

  /// Sends `command`; refused (nothing happens) while busy. A command that restarts the audio raises the busy
  /// state and goes out on the next tick; a label still being typed is committed first (the busy state disables
  /// the field, and the commit its focus loss triggers would be refused).
  mutating func send(_ command: EditorCommand, now: Date) -> [Effect] {
    guard busy == nil else { return [] }
    guard command.restartsAudio else { return [.send(command)] }
    var effects = takeLabelDraft()
    lastSerial += 1
    busy = Busy(serial: lastSerial, command: command, raisedAt: now, sentAt: nil)
    effects.append(.schedule(serial: lastSerial, after: Self.sendDelay))
    return effects
  }

  /// Return or focus loss in the label field: sends the typed label when it changes something. Unchanged text
  /// sends nothing; empty text hands the label back to the track name (sends `setLabel ""`) unless it follows
  /// already. While busy the draft is kept for the next commit.
  mutating func commitLabel() -> [Effect] {
    guard busy == nil else { return [] }
    return takeLabelDraft()
  }

  /// "Follow track": hands the label back to the track name.
  mutating func followTrackName(now: Date) -> [Effect] {
    guard busy == nil else { return [] }
    labelDraft = nil
    return send(.setLabel(""), now: now)
  }

  /// Picks `port` for `signal`; nothing when it is already chosen or no snapshot arrived yet.
  mutating func setPort(_ signal: ClockSignal, _ port: String?, now: Date) -> [Effect] {
    guard let s = snapshot, s.instance.clock[signal] != port else { return [] }
    return send(.setPort(signal, port), now: now)
  }

  /// Applies the trim draft; nothing when there is none or it equals the config's trim (the draft is dropped),
  /// and nothing while busy (the draft is kept).
  mutating func applyTrim(now: Date) -> [Effect] {
    guard let t = trimDraft, busy == nil else { return [] }
    trimDraft = nil
    let v = TrimMs.clamped(t)
    if let s = snapshot, TrimMs.clamped(s.config.trimMs) == v { return [] }
    return send(.setTrimMs(v), now: now)
  }

  /// Clears the label draft and returns the `setLabel` it calls for, if any.
  private mutating func takeLabelDraft() -> [Effect] {
    guard let draft = labelDraft else { return [] }
    labelDraft = nil
    guard let s = snapshot else { return [] }
    let typed = draft.trimmingCharacters(in: .whitespacesAndNewlines)
    if typed.isEmpty {
      return s.instance.labelFollowsTrack ? [] : [.send(.setLabel(""))]
    }
    return typed == s.instance.label ? [] : [.send(.setLabel(typed))]
  }
}
