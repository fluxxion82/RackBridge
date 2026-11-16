import SwiftUI

/// The calibration panel on a voice's calibration page (design §6): Listen, Settings, Sweep and Result, or the reason a run
/// was aborted. Everything it shows and enables comes from `CalibrationPanelModel` (UI/Core); the drafts (the
/// picker's selection, the name, A4 and the range) are `RackBridgeState.calibrationDrafts` (UI/Core
/// `CalibrationDrafts`), filled once per panel: never from this view's onAppear, which a Form runs again whenever a
/// row comes back.
struct CalibrationPanelView: View {
  @EnvironmentObject var state: RackBridgeState
  let model: CalibrationPanelModel
  let snapshot: Snapshot

  private var chosen: ListenInput? { model.choices.first { $0.id == state.calibrationDrafts.selection }?.input }

  var body: some View {
    Section {
      Text(model.patchHint)
        .font(.caption)
        .foregroundStyle(.secondary)
        .fitsWidth()
      // Idle, asking, listening and aborted (Start listening takes the voice again, Cancel included). While sweeping
      // and at the result one line stands for it: the meter grid would push the progress, Cancel and Save below the
      // editor's fold (CalibrationPanelModel.showsListen).
      if model.showsListen {
        listen
      } else {
        if let summary = model.listenSummary { Text(summary).font(.caption).foregroundStyle(.secondary).fitsWidth() }
        if let line = model.errorLine { PanelLineView(line: line) }
      }
      if model.stage == .listening { settings }
      if model.stage == .sweeping { sweep }
      if model.stage == .result { result }
      if model.stage == .aborted, !model.curve.isEmpty { CalibrationCurveView(points: model.curve) }
    } header: {
      HStack {
        Text(model.title).fitsWidth(lines: 1)
        if model.stage != .sweeping && model.stage != .result {
          Button("Close") { state.closeCalibration() }
            .controlSize(.small)
        }
      }
    }
  }

  @ViewBuilder private var listen: some View {
    // Fix F (gate E): the button under the menu, aligned right. Beside it, the line's one-line width (the menu is as wide
    // as its longest input) passed what Live's wider text leaves of 420 pt (the layout harness's every-page check).
    VStack(alignment: .trailing, spacing: 6) {
      Picker("Listen on", selection: $state.calibrationDrafts.selection) {
        if chosen == nil { Text("Choose an input").tag("") }
        // v9.12 (the owner's scenario of 2026-11-10): the channels the studio's inputs map first, titled by the port
        // ("ES-8 in 1 · Clarett 8Pre › ADAT 1"), then every other channel (AC-coupled jacks included: a VCO's audio).
        if model.studioChoices.isEmpty {
          ForEach(model.choices) { Text($0.title).tag($0.id) }
        } else {
          Section("Studio inputs") { ForEach(model.studioChoices) { Text($0.title).tag($0.id) } }
          Section("Other inputs") { ForEach(model.otherChoices) { Text($0.title).tag($0.id) } }
        }
      }
      .disabled(model.stage != .idle && model.stage != .listening && model.stage != .aborted)
      Button(model.listenButtonTitle) { if let c = chosen { state.setListenInput(c) } }
        .disabled(!model.listenEnabled(for: chosen))
    }
    // An aborted panel's Start listening takes the voice again, so it needs what Calibrate… needs: say what is missing.
    if let caption = model.listenCaption {
      Text("\(model.listenButtonTitle): \(caption)").font(.caption).foregroundStyle(.secondary).fitsWidth()
    }
    if model.choices.isEmpty {
      Text("No input device found.").font(.caption).foregroundStyle(.secondary).fitsWidth()
    }
    if let line = model.listenLine { PanelLineView(line: line) }
    if let line = model.errorLine { PanelLineView(line: line) }
    if !model.meters.isEmpty {
      // A grid: the Clarett lists twenty channels, which one column makes taller than the editor.
      LazyVGrid(columns: [GridItem(.adaptive(minimum: 130), spacing: 12, alignment: .leading)], alignment: .leading, spacing: 2) {
        ForEach(model.meters) { m in
          HStack(spacing: 6) {
            Text(m.name)
              .font(.caption2)
              .fontWeight(m.chosen ? .bold : .regular)
              .frame(width: 52, alignment: .leading)
              .lineLimit(1)
            if let p = m.peak {
              ProgressView(value: p).tint(p > 0.94 ? .orange : .accentColor)
            } else {
              Text("–").font(.caption2).foregroundStyle(.secondary)
              Spacer()
            }
          }
        }
      }
    }
  }

  @ViewBuilder private var settings: some View {
    let d = state.calibrationDrafts
    let a = OutputTrimFit.reading(d.a4)
    let l = OutputTrimFit.reading(d.lo)
    let h = OutputTrimFit.reading(d.hi)
    let problem = CalibrationSettings.problem(name: d.name, a4: a, lo: l, hi: h, library: snapshot.calibrations)
    TextField("Name", text: $state.calibrationDrafts.name)
      .textFieldStyle(.roundedBorder)   // a grouped Form draws a plain field as static text
    HStack(alignment: .bottom, spacing: 12) {
      field("A4 (Hz)", text: $state.calibrationDrafts.a4)
      field("From (V)", text: $state.calibrationDrafts.lo)
      field("To (V)", text: $state.calibrationDrafts.hi)
      Spacer(minLength: 0)
    }
    HStack {
      Button("Start") {
        if let a, let l, let h { state.startCalibration(name: d.name, a4: a, lo: l, hi: h) }
      }
      .disabled(!model.canStart || problem != nil)
      if let caption = problem ?? model.startCaption {
        Text(caption).font(.caption).foregroundStyle(.secondary).fitsWidth()
      }
    }
  }

  /// A number field under its caption (in a Form, a TextField's own label would take half the row).
  private func field(_ title: String, text: Binding<String>) -> some View {
    VStack(alignment: .leading, spacing: 2) {
      Text(title).font(.caption2).foregroundStyle(.secondary)
      TextField(title, text: text)
        .labelsHidden()
        .textFieldStyle(.roundedBorder)
        .frame(width: 90)
    }
  }

  @ViewBuilder private var sweep: some View {
    // Cancel on the progress line, above the curve: the run's stop control stays in view at 420x320 too.
    HStack {
      Text(model.progressLine ?? "").monospacedDigit().fitsWidth(ideal: 120, lines: 1)
      Button("Cancel") { state.cancelCalibration() }
        .disabled(!model.canCancel)
    }
    if let line = model.driftLine { Text(line).font(.caption).foregroundStyle(.secondary).fitsWidth() }
    // The run's range, not the points' (which would rescale with every step); Start sent these drafts.
    CalibrationCurveView(points: model.curve,
                         volts: CurveScale.sweepVolts(lo: state.calibrationDrafts.lo, hi: state.calibrationDrafts.hi,
                                                      points: model.curve))
  }

  @ViewBuilder private var result: some View {
    ForEach(model.resultLines, id: \.self) { Text($0).fitsWidth() }
    ForEach(model.warnings, id: \.self) { Text($0).foregroundStyle(.orange).fitsWidth() }
    // The name Start was given, editable: another instance's save or an import may have taken it since ("name in
    // use"), and the plug-in's Save takes another name for the same result.
    let name = state.calibrationDrafts.name
    let nameProblem = CalibrationSettings.nameProblem(name, library: snapshot.calibrations)
    TextField("Name", text: $state.calibrationDrafts.name)
      .textFieldStyle(.roundedBorder)
    Text(nameProblem ?? "Saved under this name; change it if the name is in use.")
      .font(.caption)
      .foregroundStyle(.secondary)
      .fitsWidth()
    // Fix G: Discard under the two saves; the three on one line asked for 340 pt, past what 420 pt leaves in Live.
    VStack(alignment: .leading, spacing: 6) {
      HStack {
        Button(model.saveAndUseTitle) { state.saveCalibration(use: true, name: name) }
          .disabled(!model.canSave || nameProblem != nil)
        Button("Save only") { state.saveCalibration(use: false, name: name) }
          .disabled(!model.canSave || nameProblem != nil)
      }
      if let note = model.unsavedNote {
        Text(note).font(.caption).foregroundStyle(.secondary).fitsWidth()
      }
      Button("Discard", role: .destructive) { state.closeCalibration() }
    }
    // Below the actions, so Save and Discard sit nearer the top of the editor.
    CalibrationCurveView(points: model.curve)
  }
}

/// A panel line in its tone's colour.
struct PanelLineView: View {
  let line: PanelLine

  var body: some View {
    Group {
      switch line.tone {
      case .normal: Text(line.text)
      case .secondary: Text(line.text).foregroundStyle(.secondary)
      case .warning: Text(line.text).foregroundStyle(.orange)
      case .error: Label(line.text, systemImage: "exclamationmark.circle").foregroundStyle(.red)
      }
    }
    .fitsWidth()   // fix G: wraps in the row, asks for no more
  }
}
