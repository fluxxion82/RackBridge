/// Text typed into the editor's fields and not applied yet (a `ParamSlider` readout's draft), each with its own apply
/// (Codex review, M4 fixes). A field registers its apply when it appears and unregisters when it disappears; the
/// apply does nothing without a draft. `flush()` applies them all: the plug-in calls it on main right before it drops
/// the editor's delegate (RackBridge::CloseEditor -> RackBridgeViewController.flushPendingEdits), because on VST3
/// `removed()` closes the editor before the views disappear, so a field's own `onDisappear` apply would send into a
/// dropped delegate and the typed value would be lost. `onDisappear` still applies too (a page change, a role
/// switch): after a flush it finds no draft. Main thread only.
final class PendingDrafts {
  private var next = 0
  private var applies: [(token: Int, apply: () -> Void)] = []

  init() {}

  /// Adds `apply`; the token unregisters it.
  func register(_ apply: @escaping () -> Void) -> Int {
    next += 1
    applies.append((next, apply))
    return next
  }

  func unregister(_ token: Int) {
    applies.removeAll { $0.token == token }
  }

  var count: Int { applies.count }

  /// Runs every apply registered when the flush starts, in registration order (one registered during it waits for
  /// the next flush). An apply may unregister itself or another; all stay registered otherwise.
  func flush() {
    for entry in applies {
      entry.apply()
    }
  }
}
