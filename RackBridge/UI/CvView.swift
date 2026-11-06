import SwiftUI

/// The CV role: eight slots, each a port, a range mode, a slew and the host parameter's value with its volts.
struct CvView: View {
  @EnvironmentObject var state: RackBridgeState

  var body: some View {
    let s = state.snapshot ?? Snapshot()
    ModulatorScroll { Form {
      Section {
        ForEach(1...CvSettings.slotCount, id: \.self) { n in
          CvSlotRow(slot: n, snapshot: s)
        }
      } header: {
        Text("Outputs")
      } footer: {
        VStack(alignment: .leading, spacing: 4) {
          if s.instanceId == 0 {
            Text("This instance has no slot in the bridge and drives nothing.")
          }
          Text("Each slot is the host parameter \"CV n\": automate it or map a Live device to it. The slew (0–\(Int(CvSlew.maxMs)) ms) smooths steps on the rack; Live applies automation once per block.")
        }
        .font(.caption)
        .foregroundStyle(.secondary)
      }
      .disabled(s.instanceId == 0)

      ModulatorsSectionView(snapshot: s, page: "cv")   // M5: the LFOs and envelopes, above the routes that read them
      ModSectionView(snapshot: s)   // M4: the routes from the ES-8 inputs (M5: and the modulators)
    }
    .formStyle(.grouped) }
  }
}

/// One CV slot: the port, the range and the slew on a row, the claim error under it, then the value slider with
/// the volts the range gives it.
struct CvSlotRow: View {
  @EnvironmentObject var state: RackBridgeState
  let slot: Int
  let snapshot: Snapshot
  @State private var slewDraft: String?
  @State private var draftToken: Int?
  @FocusState private var slewFocused: Bool

  private var settings: CvSlot { snapshot.instance.cv.slots[slot - 1] }

  var body: some View {
    let c = settings
    let param = Int(kParamCv1) + slot - 1
    let signal = Signal.cv(slot)
    LabeledContent(Signal.title(signal)) {
      HStack(spacing: 8) {
        PortMenu(signal: signal, snapshot: snapshot)
        Picker("Range", selection: Binding(get: { c.range }, set: { state.setCvSlot(slot: slot, range: $0, slewMs: nil) })) {
          ForEach(Choices.cvRanges) { Text($0.title).tag($0.id) }
          if !Choices.cvRanges.contains(where: { $0.id == c.range }) { Text(c.range).tag(c.range) }
        }
        .labelsHidden()
        .fixedSize()
        // A text equal to the committed value is no draft: the field editor writes the restored text back after
        // a refused entry, which would otherwise show the committed value orange (T37).
        TextField("Slew", text: Binding(get: { slewDraft ?? String(format: "%g", c.slewMs) },
                                        set: { slewDraft = $0 == String(format: "%g", c.slewMs) ? nil : $0 }),
                  prompt: Text("ms"))
          .labelsHidden()
          .textFieldStyle(.roundedBorder)
          .frame(width: 64)
          .multilineTextAlignment(.trailing)
          .foregroundStyle(slewDraft == nil ? .primary : Color.orange)
          .focused($slewFocused)
          .onSubmit { commitSlew() }
          .onChange(of: slewFocused) { _, focused in
            if !focused { commitSlew() }
          }
          // A page change flushes the drafts before the switch (ContentView), the editor's close too; leaving
          // the page by other ways still commits here (T37).
          .onAppear {
            if draftToken == nil { draftToken = state.pendingDrafts.register { commitSlew() } }
          }
          .onDisappear {
            commitSlew()
            if let token = draftToken { state.pendingDrafts.unregister(token) }
            draftToken = nil
          }
          .accessibilityLabel("\(Signal.title(signal)) slew")
          .help("Slew in milliseconds, 0–\(Int(CvSlew.maxMs)); 0 steps. Return or leaving the field applies it.")
        Text("ms").foregroundStyle(.secondary)
      }
    }
    PortErrorLine(signal: signal, snapshot: snapshot)
    ParamSlider(param: param, title: Signal.title(signal), readout: .cv(range: c.range))
      .labelsHidden()
  }

  /// Return, focus loss, a page change or the editor's close: a number within 0–`CvSlew.maxMs` is sent (the core
  /// drops it when it equals the slot's slew; the flush's closure may hold an older snapshot); anything else
  /// (empty, units, out of range) restores the field.
  private func commitSlew() {
    guard let d = slewDraft else { return }
    slewDraft = nil
    guard let v = OutputTrimFit.reading(d), (0...CvSlew.maxMs).contains(v) else { return }
    state.setCvSlot(slot: slot, range: nil, slewMs: v)
  }
}
