import SwiftUI

/// M6 (review D1): the editor's one numeric field. A value's readout with its unit (`NumericFormat`); type a value, with
/// or without a unit, and press Return (leaving the field and the editor closing apply it too; text that is not a number
/// restores the value); ↑ / ↓ step it when `step` is given (Shift: ten steps; held, they repeat; a step while typing steps
/// from the typed value); Escape drops the typed text. Text typed and not applied yet shows under an accent tint, not
/// orange (review B3: orange is for warnings). An optional caption sits above the field. The close flush applies a typed
/// value before the plug-in drops the editor's delegate (`PendingDrafts`). A state load drops the typed text unapplied
/// (`editEpoch`: it was typed against the settings before the load).
/// M6 (Codex plan round 2 #2): a callback registered once (the close flush) that runs the view's current closure: a
/// SwiftUI view's closure keeps the view value it was made from, so the view refreshes `run` when what it sends with
/// changes (a state load's new edit origin). Main thread only.
final class LatestCallback {
  var run: (() -> Void)?
  /// Test hook (the layout harness only; nil otherwise): told of each box made, so the harness can hold it weakly and
  /// check that none outlives an unmounted page (Codex plan round 3 #4: `run` captures the view, whose state holds the
  /// box, so the view clears it on disappear).
  @MainActor static var made: ((LatestCallback) -> Void)?

  @MainActor init() { LatestCallback.made?(self) }
}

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

  @Environment(\.editEpoch) private var epoch
  @State private var draft: String?
  @State private var draftToken: Int?
  /// The close flush's apply (Codex plan round 2 #2): refreshed when the state-load count moves, so a draft typed after
  /// a same-role recall (the field stays) is applied through the current `commit`, whose origin the editor accepts.
  @State private var flush = LatestCallback()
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
      flush.run = { apply() }
      if draftToken == nil {
        let box = flush
        draftToken = state.pendingDrafts.register { box.run?() }
      }
      if autofocus { focused = true }
    }
    .onChange(of: epoch) { _, _ in
      draft = nil
      flush.run = { apply() }
    }
    .onDisappear {
      apply()
      if let token = draftToken { state.pendingDrafts.unregister(token) }
      draftToken = nil
      flush.run = nil   // the closure holds this view, whose state holds the box: break the cycle (Codex plan round 3 #4)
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
