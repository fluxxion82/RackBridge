import SwiftUI

/// A host parameter on a slider with a readout, with the drag as one gesture (iPlug2 begin/send/end); a change
/// outside a drag (the readout, the stepper, the keyboard, accessibility) is a gesture of its own
/// (`RackBridgeState.setParam`). Exact values (M4 fixes): type a value into the readout (its unit optional; Return or
/// leaving the field applies it, text that is not a number restores it), click the stepper for one step, or press
/// ↑ / ↓ in the readout (Shift: ten steps). `ParamReadout` (UI/Core) holds the text and the parsing.
struct ParamSlider: View {
  @EnvironmentObject var state: RackBridgeState
  let param: Int
  let title: String
  let readout: ParamReadout
  @State private var draft: String?
  @FocusState private var focused: Bool

  var body: some View {
    let scale = state.scale(param)
    LabeledContent(title) {
      HStack(spacing: 6) {
        Slider(value: Binding(get: { state.value(param) }, set: { state.setParam(param, $0) }),
               in: scale.min...scale.max) { editing in
          if editing { state.beginGesture(param) } else { state.endGesture(param) }
        }
        .labelsHidden()
        TextField(title, text: Binding(get: { draft ?? readout.text(state.value(param)) }, set: { draft = $0 }))
          .labelsHidden()
          .textFieldStyle(.roundedBorder)
          .monospacedDigit()
          .multilineTextAlignment(.trailing)
          .frame(width: 72)
          .foregroundStyle(draft == nil ? .primary : Color.orange)
          .focused($focused)
          .onSubmit { commit() }
          .onChange(of: focused) { _, f in if !f { commit() } }
          .onKeyPress(.upArrow, phases: .down) { press in
            step(press.modifiers.contains(.shift) ? 10 : 1)
            return .handled
          }
          .onKeyPress(.downArrow, phases: .down) { press in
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
    // A slider torn down mid-drag (a role switch by undo, the editor closing) never reports the drag's end; a draft
    // still typed is applied as leaving the field would.
    .onDisappear {
      commit()
      state.endGesture(param)
    }
  }

  /// One step from the shown value; a draft being typed is dropped.
  private func step(_ n: Int) {
    draft = nil
    state.setParam(param, state.scale(param).stepped(state.value(param), by: n))
  }

  private func commit() {
    guard let d = draft else { return }
    draft = nil
    if let v = readout.parse(d) { state.setParam(param, v) }
  }
}
