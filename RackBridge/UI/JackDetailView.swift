import SwiftUI

/// One jack's page (instance-and-rack §2.2): Previous and Next within its module, who holds or reads it, its range and
/// what it sends now; for an output of this instance's interface the test level and the DMM trim (`OutputTrimBlock`, the
/// 0.2.1 Calibrate page's Output trim row for this one jack); for an input its meter, the inputs' state and the input
/// trim with this input (`TrimInputsSection`). The page holds no cleanup of its own: leaving the jack releases its test
/// level and ends an input trim run (`EditorCore.depart`, run by `go` and `settle`); `ContentView` keys the page on its
/// place, so a fit, a focus or a reference choice never carries over to another jack.
struct JackDetailView: View {
  @EnvironmentObject var state: RackBridgeState
  let port: String

  var body: some View {
    let s = state.snapshot ?? Snapshot()
    Form {
      if let d = JackDetail(s, port: port) {
        Section {
          HStack(spacing: 8) {
            Button("‹ Previous") { if let p = d.previous { state.go(.jack(port: p)) } }
              .fixedSize()
              .disabled(d.previous == nil)
              .accessibilityLabel(d.previous.map { "Previous jack, \(PortTable.displayName($0, in: s.studio.ports))" } ?? "Previous jack")
            Spacer(minLength: 8)
            Button("Next ›") { if let n = d.next { state.go(.jack(port: n)) } }
              .fixedSize()
              .disabled(d.next == nil)
              .accessibilityLabel(d.next.map { "Next jack, \(PortTable.displayName($0, in: s.studio.ports))" } ?? "Next jack")
          }
          // Selectable, as the 0.2.1 Ports page's grid was: the holder, the reservation, the range can be copied.
          Text(d.holder).fitsWidth().textSelection(.enabled)
          if let r = d.range { StatusRow("Range", r).textSelection(.enabled) }
          if let v = d.volts { StatusRow("Sending now", v).textSelection(.enabled) }
          if let e = d.elsewhere { Text(e).font(.caption).foregroundStyle(.secondary).fitsWidth().textSelection(.enabled) }
        }
        if let t = d.trim {
          Section {
            OutputTrimBlock(target: t, snapshot: s)
          } header: {
            Text("Test level and output trim")
          } footer: {
            Text("Test sends a raw level on this output (held as \"Test\"); leaving this jack, a role change or a restart releases it. Read the output with a DMM at both test levels, type both readings, press Fit, then Apply output trim (restarts the audio).")
              .sectionFooter()
          }
          .disabled(s.instanceId == 0)
        }
        if d.kind == .input && (d.meter != nil || !d.inputLines.isEmpty || d.allowInputs) {
          Section {
            if let m = d.meter {
              VStack(alignment: .leading, spacing: 2) {
                HStack(spacing: 6) {
                  Text("Meter").fitsWidth(ideal: 120, lines: 1)
                  ClipLight(on: m.clip)
                  Text(m.volts).monospacedDigit().frame(width: 70, alignment: .trailing)
                }
                InputMeterBar(fraction: m.meter, clip: m.clip)
                Text(m.trim).font(.caption).foregroundStyle(.secondary).fitsWidth(lines: 2)
              }
              .accessibilityElement(children: .combine)
            }
            ForEach(Array(d.inputLines.enumerated()), id: \.offset) { _, line in PanelLineView(line: line).font(.caption) }
            if d.retry || d.turnOn || d.allowInputs {
              HStack {
                if d.retry { Button("Retry") { state.requestInputs() } }
                if d.turnOn { Button("Turn inputs on") { state.requestInputs() } }
                // The inputs switch of Audio and timing, from here: saves "on" (no restart); the next snapshot offers Turn inputs on.
                if d.allowInputs { Button("Turn inputs on") { state.setInputsAllowed(true) } }
              }
              .controlSize(.small)
            }
          } header: {
            Text("Input")
          }
        }
        if d.trimsInput { TrimInputsSection(snapshot: s, input: port) }
      } else {
        // A snapshot without the port moves the editor to the overview (`EditorCore.settle`); this shows in between.
        Section { Text("This jack is not in the setup in use.").foregroundStyle(.secondary).fitsWidth() }
      }
    }
    .formStyle(.grouped)
  }
}

/// One output's test level and DMM trim (the 0.2.1 Calibrate page's Output trim row, one jack at a time): the test level
/// at the output's T (`OutputTrimFit.testVolts`: ±5 V on Expert Sleepers outputs, ±4.25 V on an 8.5 V port), the trim in
/// force (or the fit, marked "pending" until it is applied), the two readings, Fit and Apply output trim. A reserved
/// output (ES-8 out 7 carrying the ES-5's data) is greyed. The readings and the level they were read at live in the
/// state (`RackBridgeState.trimReading`, the host's UserDefaults), so they stay after Apply's restart, across jacks and
/// editor sessions. A pending fit is tied to its level (Codex item 83): Apply only while `OutputTrimFit.applicable`.
struct OutputTrimBlock: View {
  @EnvironmentObject var state: RackBridgeState
  let target: OutputTrimTarget
  let snapshot: Snapshot
  @FocusState private var focused: OutputTrimReadings.Field?
  /// The last Fit's result, until Apply or a reading changes, and the level it was made at.
  @State private var fit: OutputTrimFit.Fit?
  @State private var fitLevel: Double?
  /// Fit was pressed and the readings gave a trim outside the bounds; cleared when a reading changes.
  @State private var fitFailed = false

  var body: some View {
    let port = target.port
    let t = target.testVolts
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
    Group {
      HStack(spacing: 6) {
        Text("Test level").fixedSize()
        Text(armed.map { OutputTrimFit.levelText($0) + (pending ? "…" : "") } ?? "Off")
          .monospacedDigit()
          .foregroundStyle(armed == nil ? Color.secondary : Color.primary)
          .lineLimit(1)
          .frame(maxWidth: .infinity, alignment: .leading)
          .accessibilityLabel("\(label) test level \(armed.map { OutputTrimFit.levelText($0) + (pending ? ", pending" : "") } ?? "off")")
        ForEach([t, 0, -t], id: \.self) { v in
          Button(OutputTrimFit.levelText(v)) { state.setTestLevel(port: port, volts: v) }
            .fixedSize()
            .accessibilityLabel("Test level \(OutputTrimFit.levelText(v)) on \(label)")
        }
        Button("Off") { state.setTestLevel(port: port, volts: nil) }
          .fixedSize()
          .disabled(armed == nil)
      }
      .controlSize(.small)
      StatusRow("Trim", "\(OutputTrimFit.scaleText(fit?.scale ?? scale)) · \(OutputTrimFit.offsetText(fit?.offset ?? offset))\(fit == nil ? "" : " · pending")")
      // Each reading under the test level it belongs to (the level's own text: ±5 V on Expert Sleepers outputs, ±4.25 V on
      // an 8.5 V port). Apply output trim has its own line, with the reminder that Test bypasses the trim under it.
      HStack(alignment: .bottom, spacing: 12) {
        readingField(.vPlus, level: t, label: label, plus: true)
        readingField(.vMinus, level: t, label: label, plus: false)
        Spacer(minLength: 0)
        Button("Fit") {
          guard let p = plus, let m = minus, stale == nil else { return }
          fit = OutputTrimFit.fit(vPlus: p, vMinus: m, testVolts: t)
          fitLevel = fit == nil ? nil : t
          fitFailed = fit == nil
        }
        .fixedSize()
        .disabled(plus == nil || minus == nil || stale != nil)
      }
      VStack(alignment: .leading, spacing: 4) {
        Button("Apply output trim") {
          guard let f = fit, OutputTrimFit.applicable(fitLevel: fitLevel, testVolts: t, readingLevel: reading.level) else { return }
          // A fit equal to the config (exact, as `EditorCore.applyOutputTrim` compares) sends nothing and restarts
          // nothing, and the `onChange` handlers below never see a change: settle the fit here and switch Test off as an
          // applied trim does.
          if f.scale == scale && f.offset == offset {
            clearFit()
            if let test = snapshot.test { state.setTestLevel(port: test.port, volts: nil) }
          } else {
            state.applyOutputTrim(port: port, scale: f.scale, offset: f.offset)
          }
        }
        .fixedSize()
        .disabled(fit == nil || !OutputTrimFit.applicable(fitLevel: fitLevel, testVolts: t, readingLevel: reading.level))
        Text(OutputTrimFit.bypassNote).font(.caption).foregroundStyle(.secondary).fitsWidth()
      }
      if pending {
        Text("\(label): waiting for the rack").font(.caption).foregroundStyle(.secondary).fitsWidth()
      }
      if let why = target.reserved {
        Text(why == "ES-5 data" ? "\(label) carries the ES-5's data while the ES-5 is on." : "\(label): \(why)")
          .font(.caption).foregroundStyle(.secondary).fitsWidth()
      } else if let stale {
        Text(stale).font(.caption).foregroundStyle(.orange).fitsWidth()
      } else if fitFailed {
        Text("These readings give a trim outside 0.9–1.1 / ±500 mV; check the DMM and the cable.")
          .font(.caption).foregroundStyle(.red).fitsWidth()
      }
      if mine, let e = snapshot.portErrors[Signal.test] {
        Label(PortTable.errorLine(port: port, reason: e, in: snapshot.studio.ports), systemImage: "exclamationmark.circle")
          .font(.caption).foregroundStyle(.red).fitsWidth()
      }
    }
    .disabled(target.reserved != nil)
    // Also for an edit made in another editor, shown here at the next push: a fit from the old readings is dropped.
    .onChange(of: reading.vPlus) { readingChanged() }
    .onChange(of: reading.vMinus) { readingChanged() }
    // Codex item 83: a fit belongs to its level: the port's volts changing or a re-read at another level drops it.
    .onChange(of: t) { readingChanged() }
    .onChange(of: reading.level) { readingChanged() }
    // The fit stays (pending) until the config shows it; a refused apply leaves it.
    .onChange(of: scale) { _, new in if let f = fit, f.scale == new, f.offset == offset { clearFit() } }
    .onChange(of: offset) { _, new in if let f = fit, f.offset == new, f.scale == scale { clearFit() } }
  }

  /// One DMM reading under its caption ("Reading at +5 V"): the level it was read at is the caption's, from the model's
  /// test level, not a sign.
  private func readingField(_ f: OutputTrimReadings.Field, level t: Double, label: String, plus: Bool) -> some View {
    let at = OutputTrimFit.levelText(plus ? t : -t)
    return VStack(alignment: .leading, spacing: 2) {
      Text("Reading at \(at)").font(.caption2).foregroundStyle(.secondary).fixedSize()
      TextField(at, text: field(f, level: t), prompt: Text(at))
        .labelsHidden()
        .textFieldStyle(.roundedBorder)
        .frame(width: 60)
        .accessibilityLabel("\(label) reading at \(at)")
        .focused($focused, equals: f)
    }
  }

  /// A reading field bound to the stored text, written as read at `level` (the output's test level).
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
