import SwiftUI

/// The CV role: eight slots, each a port, a range mode, a slew and the host parameter's value with its volts.
struct CvView: View {
  @EnvironmentObject var state: RackBridgeState

  var body: some View {
    let s = state.snapshot ?? Snapshot()
    Form {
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

      ModSectionView(snapshot: s)   // M4: the routes from the ES-8 inputs
    }
    .formStyle(.grouped)
  }
}

/// One CV slot: the port, the range and the slew on a row, the claim error under it, then the value slider with
/// the volts the range gives it.
struct CvSlotRow: View {
  @EnvironmentObject var state: RackBridgeState
  let slot: Int
  let snapshot: Snapshot
  @State private var slewDraft: String?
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
        TextField("Slew", text: Binding(get: { slewDraft ?? String(format: "%g", c.slewMs) }, set: { slewDraft = $0 }),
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
          .onDisappear { commitSlew() }
          .accessibilityLabel("\(Signal.title(signal)) slew")
          .help("Slew in milliseconds, 0–\(Int(CvSlew.maxMs)); 0 steps. Return or leaving the field applies it.")
        Text("ms").foregroundStyle(.secondary)
      }
    }
    PortErrorLine(signal: signal, snapshot: snapshot)
    ParamSlider(param: param, title: Signal.title(signal)) { CvVolts.text(CvVolts.volts(percent: $0, range: c.range)) }
      .labelsHidden()
  }

  /// Return or focus loss: a number within 0–`CvSlew.maxMs` that differs from the slot's slew is sent; anything
  /// else (empty, units, out of range, unchanged) restores the field.
  private func commitSlew() {
    guard let d = slewDraft else { return }
    slewDraft = nil
    guard let v = OutputTrimFit.reading(d), (0...CvSlew.maxMs).contains(v), v != settings.slewMs else { return }
    state.setCvSlot(slot: slot, range: nil, slewMs: v)
  }
}
