import SwiftUI

/// A host parameter on a slider with a readout, with the drag as one gesture (iPlug2 begin/send/end); a change
/// outside a drag (keyboard, accessibility) is a gesture of its own (`RackBridgeState.setParam`).
struct ParamSlider: View {
  @EnvironmentObject var state: RackBridgeState
  let param: Int
  let title: String
  let format: (Double) -> String

  var body: some View {
    let scale = state.scale(param)
    LabeledContent(title) {
      HStack(spacing: 8) {
        Slider(value: Binding(get: { state.value(param) }, set: { state.setParam(param, $0) }),
               in: scale.min...scale.max) { editing in
          if editing { state.beginGesture(param) } else { state.endGesture(param) }
        }
        .labelsHidden()
        Text(format(state.value(param)))
          .monospacedDigit()
          .frame(width: 64, alignment: .trailing)
      }
    }
    // A slider torn down mid-drag (a role switch by undo, the editor closing) never reports the drag's end.
    .onDisappear { state.endGesture(param) }
  }
}
