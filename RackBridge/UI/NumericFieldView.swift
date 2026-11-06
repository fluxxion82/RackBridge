import SwiftUI

/// M6 (review D1): the editor's one numeric field. A value's readout with its unit (`NumericFormat`); type a value, with
/// or without a unit, and press Return (leaving the field and the editor closing apply it too; text that is not a number
/// restores the value); ↑ / ↓ step it when `step` is given (Shift: ten steps; held, they repeat; a step while typing steps
/// from the typed value); Escape drops the typed text. Text typed and not applied yet shows under an accent tint, not
/// orange (review B3: orange is for warnings). An optional caption sits above the field. The close flush applies a typed
/// value before the plug-in drops the editor's delegate (`PendingDrafts`).
struct NumericFieldView: View {
  @EnvironmentObject var state: RackBridgeState
  /// What VoiceOver says, and the prompt of an empty field.
  let title: String
  var caption: String? = nil
  let value: Double
  let format: NumericFormat
  var width: CGFloat = 64
  /// `n` steps from a value (a knob's scale: `KnobScale.stepped`); nil: no arrow keys.
  var step: ((Double, Int) -> Double)? = nil
  /// Focus the field when it appears (a knob's type-in).
  var autofocus = false
  let commit: (Double) -> Void
  /// Return applied the value, the field lost focus or Escape was pressed (a knob's type-in closes).
  var onEnd: (() -> Void)? = nil

  @State private var draft: String?
  @State private var draftToken: Int?
  @FocusState private var focused: Bool

  var body: some View {
    VStack(alignment: .leading, spacing: 1) {
      if let caption {
        Text(caption).font(.caption2).foregroundStyle(.secondary).fixedSize()
      }
      TextField(title, text: Binding(get: { draft ?? format.text(value) },
                                     set: { draft = NumericDraft.edited($0, value: value, format: format) }),
                prompt: Text(title))
        .labelsHidden()
        .textFieldStyle(.roundedBorder)
        .monospacedDigit()
        .multilineTextAlignment(.trailing)
        .frame(width: width)
        .overlay(RoundedRectangle(cornerRadius: 5).fill(Color.accentColor.opacity(draft == nil ? 0 : 0.18))
          .allowsHitTesting(false))   // fix A, review 1-5 #4: over the field (a rounded-border field paints its own fill)
        .focused($focused)
        .onSubmit {
          apply()
          onEnd?()   // fix A, Codex gate 1 #3: Return closes a knob's type-in
        }
        .onExitCommand {
          draft = nil
          onEnd?()
        }
        .onChange(of: focused) { _, f in
          if !f {
            apply()
            onEnd?()
          }
        }
        .onKeyPress(.upArrow, phases: [.down, .repeat]) { press in
          guard step != nil else { return .ignored }
          stepBy(press.modifiers.contains(.shift) ? 10 : 1)
          return .handled
        }
        .onKeyPress(.downArrow, phases: [.down, .repeat]) { press in
          guard step != nil else { return .ignored }
          stepBy(press.modifiers.contains(.shift) ? -10 : -1)
          return .handled
        }
        .accessibilityLabel(title)
        .accessibilityValue(format.text(value))
    }
    .onAppear {
      if draftToken == nil { draftToken = state.pendingDrafts.register { apply() } }
      if autofocus { focused = true }
    }
    .onDisappear {
      apply()
      if let token = draftToken { state.pendingDrafts.unregister(token) }
      draftToken = nil
    }
  }

  private func apply() {
    guard draft != nil else { return }
    let v = NumericDraft.committed(draft, format: format)
    draft = nil
    if let v { commit(v) }
  }

  private func stepBy(_ n: Int) {
    guard let step else { return }
    let from = NumericDraft.committed(draft, format: format) ?? value
    draft = nil
    commit(step(from, n))
  }
}
