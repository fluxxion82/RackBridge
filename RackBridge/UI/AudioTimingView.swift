import SwiftUI

/// Rack › Audio and timing (instance-and-rack §2.2), in two groups that say which configuration they act on
/// (`AudioTiming`, UI/Core). Playing now, the applied setup, acts at once: each interface's state with rate and buffer;
/// the process-wide timing trim with its own Apply timing trim (`setTrimMs`, the 0.2.1 Device page's Trim), shown in
/// every configuration (the bridge adds it to every command; for a module on an interface Live does not play on, that
/// output interface's trim adds to it); the alignment lines; the inputs' switch and state (`InputsSectionView`); Restart audio.
/// Part of the setup, this editor's setup draft (`RackBridgeState.hardware`, the same draft Edit setup edits), takes
/// effect with Apply setup in the Rack bar: per interface its timing trim for Live on another interface and its buffer
/// (0.2.1's Hardware › Advanced rows), each changed row saying so, and the line on which trim applies when the draft
/// moves Live. No cleanup of its own (not a maintenance place); Return in a field commits that field only.
struct AudioTimingView: View {
  @EnvironmentObject var state: RackBridgeState
  @Environment(\.accessibilityReduceMotion) private var reduceMotion
  /// The row the place names (`Place.audio(focus:)`): brought into view and flashed once the page appears.
  var focus: AudioFocus? = nil

  var body: some View {
    let s = state.snapshot ?? Snapshot()
    let m = AudioTiming(state.hardware, s)
    ScrollViewReader { proxy in
      Form {
        Section {
          // Keyed by section: Part of the setup's rows carry the same interface ids (`SectionRow`: with equal first ids
          // the Form drew Restart audio below this box and Part of the setup's footer inside its box).
          ForEach(m.interfaces.rows(in: "playing")) { row in
            let i = row.value
            VStack(alignment: .leading, spacing: 2) {
              Text(i.name).fitsWidth()
              Text(i.status).font(.caption).foregroundStyle(RackBarView.color(i.tone)).fitsWidth()
              if let e = i.startError { Caption(e, color: .orange) }
            }
            .frame(maxWidth: .infinity, alignment: .leading)
            .modifier(JumpTarget(id: i.id == m.interfaces.first?.id ? AudioFocus.playing.row : "\(AudioFocus.playing.row).\(i.id)"))
          }
          if m.interfaces.isEmpty { Caption("No audio interface in the setup in use.") }
          VStack(alignment: .leading, spacing: 4) {
            HStack(spacing: 8) {
              Text("Timing trim").fixedSize()
              Spacer(minLength: 4)
              Text(StatusText.trim(state.trimShown))
                .monospacedDigit()
                .padding(.horizontal, 3)
                // M6 (review B3): a trim not yet applied is tinted, as a typed draft; orange is for warnings.
                .background(RoundedRectangle(cornerRadius: 4).fill(Color.accentColor.opacity(state.trimDraft == nil ? 0 : 0.18)))
                .fixedSize()
              Stepper("Timing trim", value: Binding(get: { state.trimShown }, set: { state.trimDraft = TrimMs.clamped($0) }),
                      in: -TrimMs.limit...TrimMs.limit, step: TrimMs.step)
                .labelsHidden()
              Button("Apply timing trim") { state.applyTrim() }
                .fixedSize()
                .disabled(state.trimDraft == nil)
            }
            Caption(AudioTiming.playingTrimLine)
          }
          .frame(maxWidth: .infinity, alignment: .leading)
          .modifier(JumpTarget(id: AudioFocus.timingTrim.row))
          if let a = m.aligned { Caption(a) }
          ForEach(Array(m.lines.enumerated()), id: \.offset) { _, line in PanelLineView(line: line).font(.caption) }
          VStack(alignment: .leading, spacing: 4) {
            Button("Restart audio") { state.send(.restart) }
              .fixedSize()
            Caption("Stops the audio interface and starts it again; the counters start from zero.")
          }
        } header: {
          Text("Playing now")
        } footer: {
          Text("The setup in use. These act at once; Apply timing trim and Restart audio restart the audio (about half a second).")
            .sectionFooter()
        }
        InputsSectionView(snapshot: s)
        Section {
          ForEach(m.rows.rows(in: "setup")) { r in
            InterfaceSetupRow(snapshot: s, row: r.value).modifier(JumpTarget(id: AudioFocus.interface(r.value.id).row))
          }
          if m.rows.isEmpty { Caption("No audio interface in the setup: Rack › Edit setup adds one.") }
          if let line = m.liveChange { Caption(line, color: .orange) }
        } header: {
          Text("Part of the setup")
        } footer: {
          Text("These take effect with Apply setup in the bar above. " + AudioTiming.rule).sectionFooter()
        }
      }
      .formStyle(.grouped)
      .modifier(JumpRequests(proxy: proxy))   // phase E: a Show pressed on this page
      .onAppear { if let f = focus { RowJump.focus(state, proxy, row: f.row, reduceMotion: reduceMotion) } }
    }
  }
}

/// One interface of the setup draft: its timing trim for Live on another interface (0.01 ms steps, typed or stepped;
/// greyed with why while the draft has Live on this interface) and its buffer, each saying when it differs from the
/// applied value (0.2.1's Hardware › Advanced block; its removal stays in Edit setup's Advanced).
private struct InterfaceSetupRow: View {
  @EnvironmentObject var state: RackBridgeState
  let snapshot: Snapshot
  let row: AudioTiming.SetupRow

  var body: some View {
    let page = state.hardware
    let device = page.draft.devices.first { $0.id == row.id } ?? DraftDevice(id: row.id, uid: "", name: row.name)
    let trim = page.deviceTrim(device.id, snapshot)
    VStack(alignment: .leading, spacing: 6) {
      if row.named { Text(device.name).font(.subheadline).fitsWidth() }
      HStack(spacing: 8) {
        Text("Timing trim").fixedSize()
        InfoButton("Timing trim", key: HardwarePage.helpKey("Timing trim", device: device.id))
        Spacer(minLength: 4)
        DeviceTrimField(device: device, snapshot: snapshot)
          .disabled(row.trimInert)
        Stepper("Timing trim", value: Binding(get: { trim }, set: { state.setDeviceTrim(device.id, ms: $0) }),
                in: -TrimMs.limit...TrimMs.limit, step: TrimMs.deviceStep)
          .labelsHidden()
          .accessibilityLabel("\(device.name) timing trim")
          .disabled(row.trimInert)
      }
      InfoHelpText(key: HardwarePage.helpKey("Timing trim", device: device.id), text: HardwareInfo.timingTrim)
      if row.trimInert { Caption(HardwareInfo.timingTrimNoEffect) }
      if row.trimChanged { Caption(AudioTiming.changed, color: .accentColor) }
      HStack(spacing: 8) {
        Text("Buffer").fixedSize()
        InfoButton("Buffer", key: HardwarePage.helpKey("Buffer", device: device.id))
        Spacer(minLength: 4)
        ChoiceMenu("\(device.name) buffer", HardwarePage.bufferChoices.map { Choice(id: $0.map(String.init) ?? "", title: $0.map { "\($0)" } ?? "Own") },
                   selected: page.bufferFrames(device.id, snapshot).map(String.init) ?? "") { id in
          state.setDeviceBuffer(device.id, frames: Int(id))
        }
      }
      InfoHelpText(key: HardwarePage.helpKey("Buffer", device: device.id), text: HardwareInfo.buffer)
      if row.bufferChanged { Caption(AudioTiming.changed, color: .accentColor) }
    }
    .frame(maxWidth: .infinity, alignment: .leading)
  }
}

/// Review of 0.2.1, finding 1: an interface's timing trim field (phase D: on Audio and timing, Part of the setup). Its typed text is the page's (`HardwarePage.trimEntry`),
/// so a Revert, a completed Apply, another editor's studio or a replaced interface cancels it, and it is committed
/// only for the interface it was typed for: Return or the field losing the keyboard commits (a text that is not a
/// number is dropped), Escape drops it (the editor's key monitor hands Escape to a focused field of ours), Apply
/// commits it first (Apply setup in the Rack bar), and a page change or the editor's close flushes it (`PendingDrafts`). A valid typed value counts
/// as a change at once (its check runs, Apply can follow). ↑ / ↓ step 0.01 ms from the typed value.
private struct DeviceTrimField: View {
  @EnvironmentObject var state: RackBridgeState
  let device: DraftDevice
  let snapshot: Snapshot
  @FocusState private var focused: Bool
  /// Its commit in `PendingDrafts` (a page change and the editor's close flush it); the page's guards make a flush after
  /// a reset or a replaced interface a no-op.
  @State private var flushToken: Int?

  var body: some View {
    let page = state.hardware
    let pending = page.trimEntry?.device == device.id
    TextField("\(device.name) timing trim", text: Binding(get: { state.hardware.trimText(device.id, snapshot) },
                                                         set: { v in state.typeDeviceTrim(device.id, v) }))
      .labelsHidden()
      .textFieldStyle(.roundedBorder)
      .monospacedDigit()
      .multilineTextAlignment(.trailing)
      .frame(width: 80)
      .overlay(RoundedRectangle(cornerRadius: 5).fill(Color.accentColor.opacity(pending ? 0.18 : 0)).allowsHitTesting(false))
      .focused($focused)
      .onSubmit { state.commitDeviceTrimText() }
      .onExitCommand { state.setHardwareView { $0.cancelTrim() } }
      .onChange(of: focused) { _, f in if !f { state.commitDeviceTrimText() } }
      .onKeyPress(.upArrow, phases: [.down, .repeat]) { press in step(press.modifiers.contains(.shift) ? 10 : 1) }
      .onKeyPress(.downArrow, phases: [.down, .repeat]) { press in step(press.modifiers.contains(.shift) ? -10 : -1) }
      .accessibilityLabel("\(device.name) timing trim")
      .accessibilityValue(StatusText.deviceTrim(page.deviceTrim(device.id, snapshot)))
      .onAppear {
        let st = state   // weak: the registration must not keep the state alive
        if flushToken == nil { flushToken = st.pendingDrafts.register { [weak st] in st?.commitDeviceTrimText() } }
      }
      .onDisappear {
        state.commitDeviceTrimText()
        if let t = flushToken { state.pendingDrafts.unregister(t) }
        flushToken = nil
      }
  }

  private func step(_ n: Int) -> KeyPress.Result {
    state.stepDeviceTrim(device.id, by: n)
    return .handled
  }
}
