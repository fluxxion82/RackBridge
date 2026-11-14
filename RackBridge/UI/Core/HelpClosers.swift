import Foundation

/// Hardware page 0.2.1 (review): the info texts open now, each registered under an identity of its own and the editor
/// that owns it (its root view), with what closes it. Escape in an editor closes that editor's texts only
/// (`EditorRootView`); a button of another editor never removes this one's registration (keys are never titles).
/// Main thread only.
final class HelpClosers {
  private var entries: [UUID: (owner: ObjectIdentifier, close: () -> Void)] = [:]
  /// Ids whose view has disappeared or been dismantled: a late callback (AppKit detaches the subtree after SwiftUI's
  /// onDisappear) may not register them again until the view appears again (`revive`).
  private var retired: Set<UUID> = []

  init() {}

  func mayRegister(_ id: UUID) -> Bool { !retired.contains(id) }

  func opened(_ id: UUID, owner: AnyObject, close: @escaping () -> Void) {
    guard mayRegister(id) else { return }
    entries[id] = (ObjectIdentifier(owner), close)
  }

  /// The view went (onDisappear, dismantled): its registration goes and cannot come back by a late callback.
  func retire(_ id: UUID) {
    entries[id] = nil
    retired.insert(id)
  }

  /// The same view appeared again: it may register.
  func revive(_ id: UUID) { retired.remove(id) }

  func closed(_ id: UUID) { entries[id] = nil }

  /// Closes every text `owner` has open; true when one was (the Escape that closed it is then the editor's).
  @discardableResult
  func closeAll(owner: AnyObject) -> Bool {
    let key = ObjectIdentifier(owner)
    let mine = entries.filter { $0.value.owner == key }
    guard !mine.isEmpty else { return false }
    for id in mine.keys { entries[id] = nil }
    mine.values.forEach { $0.close() }
    return true
  }
}
