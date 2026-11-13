import SwiftUI

/// The calibration panel (M3: `CalibrationPanelView`, open while a voice is being calibrated; while none is, a
/// Calibrate… per active voice, as on the Voice page: `VoiceCalibration.entries`), the calibration library
/// (import, delete, rescan; a selected table's curve) and the per-output trim (Task 17b: every level and Cv12 output of
/// the instance's device, in sections by module): a test level per output at its row's level, the two DMM readings,
/// Fit, and Apply (which restarts the audio, as every config change). Procedure: docs/testing/m2-output-trim.md.
struct CalibrateView: View {
  @EnvironmentObject var state: RackBridgeState
  /// The table whose Delete was pressed, while its confirmation is up.
  @State private var deleting: String?
  /// The name shown in the dialog's title; kept after `deleting` clears so the title never empties while it animates out.
  @State private var deleteName = ""

  var body: some View {
    let s = state.snapshot ?? Snapshot()
    let entries = VoiceCalibration.entries(s)
    // M4 fixes: the reader keeps an Output trim row in view when one of its fields gains focus or is submitted
    // (the owner saw the page scroll away from the row; not reproduced offscreen).
    ScrollViewReader { proxy in
      Form {
        // Once per body (the model reads the remembered input from UserDefaults).
        if let panel = state.calibrationPanel, panel.stage != .closed {
          CalibrationPanelView(model: panel, snapshot: s)
        } else if !entries.isEmpty {
          // No panel: a way to open one here, so Close (or leaving the page) is not a trip back to the Voice page.
          Section {
            ForEach(entries) { e in
              // M4 fixes (R21): one row per voice (its caption inside it), the button beside the label while both fit,
              // under it otherwise (at 420 pt the label ran into the button).
              VStack(alignment: .leading, spacing: 4) {
                ViewThatFits(in: .horizontal) {
                  HStack(spacing: 8) {
                    Text(e.title).lineLimit(1).fixedSize()
                    Spacer(minLength: 8)
                    CalibrateButton(voice: e.voice, snapshot: s, page: .constant(.calibrate))
                  }
                  VStack(alignment: .leading, spacing: 4) {
                    Text(e.title)
                    CalibrateButton(voice: e.voice, snapshot: s, page: .constant(.calibrate))
                  }
                }
                if let caption = e.button.caption {
                  Text("Calibrate voice \(e.voice): \(caption)")
                    .font(.caption)
                    .foregroundStyle(.secondary)
                    .fitsWidth()
                }
                if let note = e.note {   // Task 17b: the table's volts against the port's
                  Label("Voice \(e.voice): \(note)", systemImage: "exclamationmark.triangle")
                    .font(.caption)
                    .foregroundStyle(.orange)
                    .fitsWidth()
                }
              }
            }
          } header: {
            Text("Calibrate a voice")
          } footer: {
            Text("Opens the calibration panel here, as Calibrate… on the Voice page does. Leaving this page closes the panel and ends a run.")
              .sectionFooter()
          }
        }
        Section {
          if s.calibrations.isEmpty {
            Text("No tables. Import a Silent Way calibration file, or copy files into the folder and press Rescan.")
              .font(.caption)
              .foregroundStyle(.secondary)
              .fitsWidth()
          }
          ForEach(s.calibrations, id: \.self) { name in
            let selected = s.calibration.library?.name == name
            LabeledContent {
              Button("Delete") { deleteName = name; deleting = name }
                .controlSize(.small)
            } label: {
              // Selecting shows the table's curve and summary below the list, or "imported" (design §6).
              Button { state.selectCalibration(selected ? nil : name) } label: {
                MenuChoiceLabel(title: name, marked: selected)
              }
              .buttonStyle(.plain)
            }
          }
          if let table = s.calibration.library {
            let detail = LibraryTableModel(table, ports: s.studio.ports)
            if !detail.imported, !detail.curve.isEmpty { CalibrationCurveView(points: detail.curve) }
            // By offset: two equal lines would repeat an id.
            ForEach(Array(detail.lines.enumerated()), id: \.offset) {
              Text($0.element).font(.caption).foregroundStyle(.secondary).fitsWidth()
            }
          }
          HStack {
            // The prompt runs modally on the main thread: never open it while a restart is running.
            Button("Import…") {
              if let file = CalibrationImportPrompt.run() { state.send(.importCalibration(path: file.path, name: file.name)) }
            }
            .disabled(!state.editable)
            Button("Rescan") { state.send(.rescanCalibrations) }
          }
        } header: {
          Text("Calibration tables")
        } footer: {
          Text("Silent Way format, one line per MIDI note. Tables are chosen per voice on the Voice page; Calibrate… (above, or on a voice row there) makes one. Select a table to see its curve.")
            .sectionFooter()
        }

        Section {
          // Task 17b: every level and Cv12 output of the instance's device, by module.
          ForEach(OutputTrimTarget.groups(s), id: \.module) { g in
            Text(g.module).font(.caption).foregroundStyle(.secondary)
            ForEach(g.rows) { t in
              OutputTrimRow(target: t, snapshot: s) {
                // After the focus or Return has settled; with no anchor SwiftUI scrolls only when the row is not
                // visible, so a page that did not move stays where it is.
                DispatchQueue.main.asyncAfter(deadline: .now() + 0.1) { proxy.scrollTo("trim.\(t.port)") }
              }
              .id("trim.\(t.port)")
            }
          }
        } header: {
          Text("Output trim")
        } footer: {
          Text("Test sends a raw level on the output (claimed as \"Test\"; it is released by Off, by leaving this page, by a role change and by a restart). Read the output with a DMM at the row's two test levels (±5 V on Expert Sleepers outputs, half the range on a smaller one), type both, press Fit, then Apply (restarts the audio). Apply switches Test off; Test bypasses the trim, so check the trimmed output through a CV slot or a voice on Linear, not Test.")
            .sectionFooter()
        }
        .disabled(s.instanceId == 0)

        TrimInputsSection(snapshot: s)   // M4: the ES-8 inputs' loopback trim
      }
      .formStyle(.grouped)
      // On the Form, not the Section: a modifier on a Section inside a Form applies per row, so the dialog sits on the Form.
      .confirmationDialog("Delete \"\(deleteName)\"?",
                          isPresented: Binding(get: { deleting != nil }, set: { if !$0 { deleting = nil } })) {
        Button("Delete", role: .destructive) {
          if let n = deleting { state.send(.deleteCalibration(n)) }
          deleting = nil
        }
      } message: {
        Text("Voices using it play Linear until another table is chosen.")
      }
      .onDisappear {
        // The current snapshot, not the one this body was built from. `setTestLevel` is refused while busy (an Apply
        // restart); nothing is lost then: the restart's new generation releases the level plug-in side.
        if let t = state.snapshot?.test { state.setTestLevel(port: t.port, volts: nil) }
        // Leaving the page ends the calibration panel and any run (design §6); a no-op while it is closed.
        state.closeCalibration()
        // M4: and the input trim run, which nothing would show (a no-op while none is shown).
        state.closeInputTrim()
      }
    }
  }
}

/// One output (Task 17b: by port): the test level menu at the row's level T (`OutputTrimFit.testVolts`: ±5 V on Expert
/// Sleepers outputs, ±4.25 V on an 8.5 V port), the two readings, Fit and Apply; the trim in force (or the fit, marked
/// "pending" until it is applied: M6, review B3) beside the output's name. A reserved output (ES-8 out 7 carrying the
/// ES-5's data) is greyed. The two readings and the level they were read at live in the state
/// (`RackBridgeState.trimReading`, the host's UserDefaults: M4 fixes), so they stay after Apply's restart, across page
/// visits and editor sessions. A pending fit is tied to its level (Codex item 83): Apply only while
/// `OutputTrimFit.applicable(fitLevel:testVolts:readingLevel:)`.
struct OutputTrimRow: View {
  @EnvironmentObject var state: RackBridgeState
  let target: OutputTrimTarget
  let snapshot: Snapshot
  /// Called when a reading field gains focus or is submitted (the page keeps this row in view: M4 fixes).
  var onFieldFocus: () -> Void = {}
  @FocusState private var focused: OutputTrimReadings.Field?
  /// The last Fit's result, until Apply or a reading changes, and the level it was made at.
  @State private var fit: OutputTrimFit.Fit?
  @State private var fitLevel: Double?
  /// Fit was pressed and the readings gave a trim outside the bounds; cleared when a reading changes.
  @State private var fitFailed = false

  /// T18-8: the row's title with its label (the part before " · ") no wider than "ESX-8CV out 88": a 24-code-point label
  /// loses its module's middle (the section heading names the module), so the line fits 420 pt.
  static func shortTitle(_ title: String) -> String {
    guard let r = title.range(of: " · ") else { return PortMenu.shortened(title, fitting: "ESX-8CV out 88") }
    return PortMenu.shortened(String(title[..<r.lowerBound]), fitting: "ESX-8CV out 88") + title[r.lowerBound...]
  }

  var body: some View {
    let port = target.port
    let t = target.testVolts
    let es5Data = target.reserved == "ES-5 data"
    let scale = snapshot.config.outputTrim(port).scale
    let offset = snapshot.config.outputTrim(port).offset
    let mine = snapshot.test?.port == port
    let armed = mine ? snapshot.test?.volts : nil
    let pending = mine && snapshot.test?.pending == true   // requested, not yet at the rack (the plug-in retries)
    let reading = state.trimReading(port: port)
    let plus = OutputTrimFit.reading(reading.vPlus)
    let minus = OutputTrimFit.reading(reading.vMinus)
    let stale = OutputTrimFit.staleLine(reading, testVolts: t)
    let label = PortTable.displayName(port, in: snapshot.studio.ports)
    // M4 fixes: one Form row per output (the trim and its caption lines), so the Form's rows do not change with the
    // snapshot's per-output state.
    VStack(alignment: .leading, spacing: 4) {
      // Fix F (gate E): the name and the trim on a line, the controls on the next, aligned right; not a LabeledContent,
      // which Live lays out on one line at its full width (about 420 pt here, wider than a 420 pt window). Each line
      // keeps more than 6 % of 420 pt free (Live's wider text; the layout harness's every-page check).
      VStack(alignment: .leading, spacing: 4) {
        HStack(alignment: .firstTextBaseline, spacing: 8) {
          // T18-8: a 24-code-point label shortened (its module's middle; the section heading names the module) so the
          // line fits 420 pt; VoiceOver keeps the full label.
          Text(OutputTrimRow.shortTitle(target.title))
            .fixedSize()
            .accessibilityLabel(target.title)
          Text("\(OutputTrimFit.scaleText(fit?.scale ?? scale)) · \(OutputTrimFit.offsetText(fit?.offset ?? offset))\(fit == nil ? "" : " · pending")")
            .monospacedDigit()
            .lineLimit(1)
            .foregroundStyle(fit == nil ? Color.secondary : Color.primary)
            .frame(maxWidth: .infinity, alignment: .leading)
        }
        HStack(spacing: 8) {
          Menu(armed.map { OutputTrimFit.levelText($0) + (pending ? "…" : "") } ?? "Test") {
            Button(OutputTrimFit.levelText(t)) { state.setTestLevel(port: port, volts: t) }
            Button("0 V") { state.setTestLevel(port: port, volts: 0) }
            Button(OutputTrimFit.levelText(-t)) { state.setTestLevel(port: port, volts: -t) }
            Button("Off") { state.setTestLevel(port: port, volts: nil) }
              .disabled(armed == nil)
          }
          .fixedSize()
          .accessibilityLabel("\(label) test level")
          .accessibilityValue(armed.map { OutputTrimFit.levelText($0) + (pending ? ", pending" : "") } ?? "Off")
          TextField("V+", text: field(.vPlus, level: t), prompt: Text("V+"))
            .labelsHidden()
            .textFieldStyle(.roundedBorder)
            .frame(width: 60)
            .accessibilityLabel("\(label) reading at \(OutputTrimFit.levelText(t))")
            .focused($focused, equals: .vPlus)
            .onSubmit { onFieldFocus() }
          TextField("V−", text: field(.vMinus, level: t), prompt: Text("V−"))
            .labelsHidden()
            .textFieldStyle(.roundedBorder)
            .frame(width: 60)
            .accessibilityLabel("\(label) reading at \(OutputTrimFit.levelText(-t))")
            .focused($focused, equals: .vMinus)
            .onSubmit { onFieldFocus() }
          Button("Fit") {
            guard let p = plus, let m = minus, stale == nil else { return }
            fit = OutputTrimFit.fit(vPlus: p, vMinus: m, testVolts: t)
            fitLevel = fit == nil ? nil : t
            fitFailed = fit == nil
          }
          .disabled(plus == nil || minus == nil || stale != nil)
          Button("Apply") {
            guard let f = fit, OutputTrimFit.applicable(fitLevel: fitLevel, testVolts: t, readingLevel: reading.level) else { return }
            // A fit equal to the config (exact, as `EditorCore.applyOutputTrim` compares; a fit is within the bounds,
            // so its clamping changes nothing) sends nothing and restarts nothing, and the `onChange` handlers below
            // never see a change: settle the fit here and switch Test off as an applied trim does.
            if f.scale == scale && f.offset == offset {
              clearFit()
              if let test = snapshot.test { state.setTestLevel(port: test.port, volts: nil) }
            } else {
              state.applyOutputTrim(port: port, scale: f.scale, offset: f.offset)
            }
          }
          .disabled(fit == nil || !OutputTrimFit.applicable(fitLevel: fitLevel, testVolts: t, readingLevel: reading.level))
        }
        .frame(maxWidth: .infinity, alignment: .trailing)
      }
      .disabled(target.reserved != nil)
      // Also for an edit made in another editor, shown here at the next push: a fit from the old readings is dropped.
      .onChange(of: reading.vPlus) { readingChanged() }
      .onChange(of: reading.vMinus) { readingChanged() }
      // Codex item 83: a fit belongs to its level: the port's volts changing (another editor's outVolts) or a re-read at
      // another level drops it, whether or not a field's text changed.
      .onChange(of: t) { readingChanged() }
      .onChange(of: reading.level) { readingChanged() }
      // The fit stays (pending) until the config shows it; a refused apply leaves it.
      .onChange(of: scale) { _, new in if let f = fit, f.scale == new, f.offset == offset { clearFit() } }
      .onChange(of: offset) { _, new in if let f = fit, f.offset == new, f.scale == scale { clearFit() } }
      .onChange(of: focused) { _, new in if new != nil { onFieldFocus() } }
      if pending {
        Text("\(label): waiting for the rack")
          .font(.caption)
          .foregroundStyle(.secondary)
          .fitsWidth()
      }
      if es5Data {
        Text("\(label) carries the ES-5's data while the ES-5 is on.")
          .font(.caption)
          .foregroundStyle(.secondary)
          .fitsWidth()
      } else if let why = target.reserved {
        Text("\(label): \(why)")
          .font(.caption)
          .foregroundStyle(.secondary)
          .fitsWidth()
      } else if let stale {
        Text(stale)
          .font(.caption)
          .foregroundStyle(.orange)
          .fitsWidth()
      } else if fitFailed {
        Text("These readings give a trim outside 0.9–1.1 / ±500 mV; check the DMM and the cable.")
          .font(.caption)
          .foregroundStyle(.red)
          .fitsWidth()
      }
      if mine, let e = snapshot.portErrors[Signal.test] {
        Label(PortTable.errorLine(port: port, reason: e, in: snapshot.studio.ports), systemImage: "exclamationmark.circle")
          .font(.caption)
          .foregroundStyle(.red)
          .fitsWidth()
      }
    }
  }

  /// A reading field bound to the stored text, written as read at `level` (the row's test level).
  private func field(_ f: OutputTrimReadings.Field, level: Double) -> Binding<String> {
    Binding(get: { f == .vPlus ? state.trimReading(port: target.port).vPlus : state.trimReading(port: target.port).vMinus },
            set: { state.setTrimReading(port: target.port, f, $0, level: level) })
  }

  private func clearFit() {
    fit = nil
    fitLevel = nil
  }

  /// A fit belongs to the readings it was made from, at their level.
  private func readingChanged() {
    clearFit()
    fitFailed = false
  }
}
