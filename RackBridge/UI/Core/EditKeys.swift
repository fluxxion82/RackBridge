import Foundation

/// The standard editing shortcuts the editor answers itself while one of its text fields is being edited (C24: Cmd-V
/// did nothing in the calibration panel's Name field inside Live). In a standalone app these come from the Edit
/// menu: AppKit offers a Cmd-key event to the key window's views (`performKeyEquivalent`) and then to the main menu,
/// whose Edit items send `cut:`, `copy:`, `paste:`, `selectAll:`, `undo:` and `redo:` to the first responder. A plug-in
/// window lives in the host's application, so the menu is the host's: Live has no such Edit items wired to the first
/// responder and handles Cmd-V and friends itself, and the text field's field editor never sees them (plain typing
/// is a keyDown, which reaches the field editor directly). `EditorRootView` (UI/RackBridgeViewController.swift)
/// intercepts these key events for the editor's window (an editable field's, or Copy on selectable text) and performs
/// the action on the field editor, except undo and redo, which it consumes without acting; this is the pure mapping.
///
/// Escape (`cancel`, M6 gate A #7) is the same story the other way round: Live closes its plug-in window on Escape, so
/// in a knob's type-in it discarded the draft and closed the whole window. `EditorRootView` takes Escape for an
/// editable field of ours before Live sees it and hands it to that field's editor alone (SwiftUI's `onExitCommand`).
enum EditKeyAction: Equatable {
  case cut, copy, paste, selectAll, undo, redo, cancel

  /// The action for a key event: `characters` is the key without modifiers (`charactersIgnoringModifiers`); the
  /// flags are the event's. Command alone with x, c, v, a or z; Command-Shift-Z is redo; Escape with no modifier is
  /// cancel. Anything else (Option or Control held, another key, no Command) is nil and left to the host.
  static func action(characters: String?, command: Bool, shift: Bool, option: Bool, control: Bool) -> EditKeyAction? {
    if characters == "\u{1B}" { return command || shift || option || control ? nil : .cancel }
    guard command, !option, !control, let c = characters?.lowercased(), c.count == 1 else { return nil }
    switch (c, shift) {
    case ("x", false): return .cut
    case ("c", false): return .copy
    case ("v", false): return .paste
    case ("a", false): return .selectAll
    case ("z", false): return .undo
    case ("z", true): return .redo
    default: return nil
    }
  }

  /// M6 (design §10.2): ⌘Z / ⇧⌘Z go to the editor's own history when no editable field of the editor is being edited
  /// (a field's own undo stays consumed: its undo manager is the host's). The view hands the key on to the host when the
  /// history has nothing to send.
  static func goesToHistory(_ action: EditKeyAction, editingField: Bool) -> Bool {
    (action == .undo || action == .redo) && !editingField
  }
}
