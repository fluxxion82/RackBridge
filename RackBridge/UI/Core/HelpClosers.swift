import Foundation

/// Hardware page 0.2.1 (review): one info button's registration identity, owned by the button's view state and shared
/// with its late callbacks. `retired` once the view has disappeared or been dismantled: a late callback (AppKit detaches
/// the subtree after SwiftUI's onDisappear) checks it and registers nothing. Released with the view, so nothing of a
/// gone button stays behind.
final class HelpToken {
  let id = UUID()
  var retired = false

  init() {}
}

/// The info texts open now, each under its button's token and the editor that owns it (its root view), with what
/// closes it: live registrations only. Escape in an editor closes that editor's texts only (`EditorRootView`); a button
/// of another editor never removes this one's registration (keys are never titles). Main thread only.
final class HelpClosers {
  private var entries: [UUID: (owner: ObjectIdentifier, close: () -> Void)] = [:]

  init() {}

  /// The live registrations.
  var count: Int { entries.count }

  func opened(_ token: HelpToken, owner: AnyObject, close: @escaping () -> Void) {
    guard !token.retired else { return }
    entries[token.id] = (ObjectIdentifier(owner), close)
  }

  func closed(_ token: HelpToken) { entries[token.id] = nil }

  /// The view went (onDisappear, dismantled): its registration goes, and its token refuses late callbacks.
  func retire(_ token: HelpToken) {
    token.retired = true
    entries[token.id] = nil
  }

  /// The same view appeared again: its token may register.
  func revive(_ token: HelpToken) { token.retired = false }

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
