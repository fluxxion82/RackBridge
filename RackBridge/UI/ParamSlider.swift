import SwiftUI

/// A host parameter on a slider with a readout, with the drag as one gesture (iPlug2 begin/send/end); a change
/// outside a drag (the readout, the stepper, the keyboard, accessibility) is a gesture of its own
/// (`RackBridgeState.setParam`). Exact values (M4 fixes): type a value into the readout (its unit optional; Return or
/// leaving the field applies it, text that is not a number restores it), click the stepper for one step, or press
/// ↑ / ↓ in the readout (Shift: ten steps; held, they repeat). A step while typing steps from the typed value.
/// `ParamReadout` and `ParamDraft` (UI/Core) hold the text, the parsing and the draft's rules.
struct ParamSlider: View {
  @EnvironmentObject var state: RackBridgeState
  let param: Int
  let title: String
  let readout: ParamReadout
  @State private var draft: String?
  @State private var draftToken: Int?
  /// The readout the view has now: the close-flush closure is registered once, and a `readout` it captured would be the
  /// first one (a CV slot's range changing under a mounted slider), so it parses a typed draft through this instead.
  @State private var current = CurrentReadout()
  @FocusState private var focused: Bool

  var body: some View {
    let scale = state.scale(param)
    let _ = { current.readout = readout }()   // not state SwiftUI observes: a plain reference the flush reads
    LabeledContent(title) {
      HStack(spacing: 6) {
        Slider(value: Binding(get: { state.value(param) }, set: { state.setParam(param, $0) }),
               in: scale.min...scale.max) { editing in
          if editing { state.beginGesture(param) } else { state.endGesture(param) }
        }
        .labelsHidden()
        TextField(title, text: Binding(get: { draft ?? readout.text(state.value(param)) },
                                       set: { draft = $0 == readout.text(state.value(param)) ? nil : $0 }))
          .labelsHidden()
          .textFieldStyle(.roundedBorder)
          .monospacedDigit()
          .multilineTextAlignment(.trailing)
          .frame(width: 72)
          // M6 (review B3): a draft is tinted, as NumericFieldView's; orange is for warnings. An overlay (fix A): a
          // rounded-border field paints its own fill over a background.
          .overlay(RoundedRectangle(cornerRadius: 5).fill(Color.accentColor.opacity(draft == nil ? 0 : 0.18))
            .allowsHitTesting(false))
          .focused($focused)
          .onSubmit { commit() }
          .onChange(of: focused) { _, f in if !f { commit() } }
          .onKeyPress(.upArrow, phases: [.down, .repeat]) { press in   // held: repeats
            step(press.modifiers.contains(.shift) ? 10 : 1)
            return .handled
          }
          .onKeyPress(.downArrow, phases: [.down, .repeat]) { press in
            step(press.modifiers.contains(.shift) ? -10 : -1)
            return .handled
          }
          .accessibilityLabel("\(title) value")
          .help("Type a value and press Return; ↑ and ↓ step it (Shift: ten steps).")
        Stepper(title, onIncrement: { step(1) }, onDecrement: { step(-1) })
          .labelsHidden()
          .accessibilityLabel("\(title) step")
      }
    }
    // The editor's close applies a typed draft before the plug-in drops its delegate (`PendingDrafts`,
    // RackBridge::CloseEditor): on VST3 that comes before this view disappears, so onDisappear alone would lose it.
    .onAppear {
      if draftToken == nil { draftToken = state.pendingDrafts.register { commit() } }
    }
    // A slider torn down mid-drag (a role switch by undo, a page change) never reports the drag's end; a draft still
    // typed is applied as leaving the field would. After the close's flush both find nothing left to do.
    .onDisappear {
      commit()
      state.endGesture(param)
      if let token = draftToken { state.pendingDrafts.unregister(token) }
      draftToken = nil
    }
  }

  /// One step from the typed value when there is one (applied with the step, one gesture), else from the shown one.
  private func step(_ n: Int) {
    let v = ParamDraft.stepped(draft, shown: state.value(param), by: n, readout: readout, scale: state.scale(param))
    draft = nil
    state.setParam(param, v)
  }

  private func commit() {
    guard draft != nil else { return }
    let v = ParamDraft.committed(draft, readout: current.readout ?? readout)
    draft = nil
    if let v { state.setParam(param, v) }
  }
}

/// The latest `ParamReadout` a `ParamSlider` was built with (a reference, so a closure registered earlier reads it).
final class CurrentReadout {
  var readout: ParamReadout?
}
