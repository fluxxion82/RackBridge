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
          Text("Each slot is the host parameter \"CV n\": automate it or map a Live device to it.")
        }
        .sectionFooter()
      }
      .disabled(s.instanceId == 0)

      ModulatorsSectionView(snapshot: s, page: "cv")   // M5: the LFOs and envelopes, above the routes that read them
      ModSectionView(snapshot: s)   // M4: the routes from the inputs (M5: and the modulators)
    }
    .formStyle(.grouped) }
  }
}

/// One CV slot: the port, the range and the slew on a row (with what the output carries under the slot's name, M6),
/// the claim error under it, then the value slider with the volts the range gives it.
struct CvSlotRow: View {
  @EnvironmentObject var state: RackBridgeState
  let slot: Int
  let snapshot: Snapshot

  private var settings: CvSlot { snapshot.instance.cv.slots[slot - 1] }

  var body: some View {
    let c = settings
    let param = Int(kParamCv1) + slot - 1
    let signal = Signal.cv(slot)
    LabeledContent {
      HStack(spacing: 8) {
        PortMenu(signal: signal, snapshot: snapshot)
        Picker("Range", selection: Binding(get: { c.range }, set: { state.setCvSlot(slot: slot, range: $0, slewMs: nil) })) {
          ForEach(Choices.cvRanges) { Text($0.title).tag($0.id) }
          if !Choices.cvRanges.contains(where: { $0.id == c.range }) { Text(c.range).tag(c.range) }
        }
        .labelsHidden()
        .fixedSize()
        // M6 (review D1, C3): the shared field: the slew with its unit, ↑ / ↓, a tinted draft (not orange); a page
        // change and the editor's close apply a typed value (PendingDrafts), as before.
        NumericFieldView(title: "\(Signal.title(signal)) slew", value: c.slewMs, format: .milliseconds, width: 76,
                         step: { CvSlotRow.slewScale.stepped($0, by: $1) },
                         commit: { state.setCvSlot(slot: slot, range: nil, slewMs: $0) })
          .help("The slot's own slew, 0–\(Int(CvSlew.maxMs)) ms (0 steps), after its routes' slews.")
      }
    } label: {
      Text(Signal.title(signal))
      // M6: what the jack carries. Caption size (T18-8's topology A pages at 420 pt with Live's text): at body size the
      // volts widened the slot's label past the window when the port carries a level.
      if let v = OutputVolts.text(port: c.port, signal: signal, snapshot) { Text(v).font(.caption).monospacedDigit() }
    }
    PortErrorLine(signal: signal, snapshot: snapshot)
    ParamSlider(param: param, title: Signal.title(signal), readout: .cv(range: c.range))
      .labelsHidden()
  }

  /// The slew field's ↑ / ↓: 0…10 s, 100 ms a step (Shift: 1 s).
  static let slewScale = KnobScale(0...CvSlew.maxMs, default: 5, resolution: 1)
}
