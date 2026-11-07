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
  /// history has nothing to send. Fix E (Codex gate 5 #2): only when the focus is this editor's, or nobody's in a window
  /// holding this editor alone: an editable text outside the editor (the host's, a sibling's) and another editor in the
  /// same window keep their own ⌘Z.
  static func goesToHistory(_ action: EditKeyAction, focus: EditFocus) -> Bool {
    guard action == .undo || action == .redo else { return false }
    switch focus {
    case .ownField(let editable): return !editable
    case .own: return true
    case .foreignText, .otherEditor: return false
    case .nobody(let soleEditor): return soleEditor
    }
  }

  /// Fix I1 (the Live checklist, recheck of fix H): Escape while the keyboard is on a view of this editor that is no box
  /// being edited (a knob that a drag or a click focused, selectable text) frees that focus before the window gets the
  /// key, so it reaches the window as it does before any knob is touched (the window its own first responder), and Live
  /// closes the window. With the knob's SwiftUI focus left in place Escape never reached Live, and nothing took it away.
  /// A box being edited takes Escape itself (`cancel`); a focus outside the editor is not ours to free.
  static func escapeFreesFocus(_ focus: EditFocus) -> Bool {
    switch focus {
    case .own, .ownField(editable: false): return true
    case .ownField(editable: true), .foreignText, .otherEditor, .nobody: return false
    }
  }
}

/// Fix E (Codex gate 5 #2): where the keyboard focus of the editor's window is, as `EditorRootView` sees it from its
/// first responder.
enum EditFocus: Equatable {
  /// A text view inside this editor (a field's editor when `editable`; selectable text otherwise).
  case ownField(editable: Bool)
  /// Another view inside this editor (a knob, the page).
  case own
  /// An editable text outside every editor in the window (the host's, or a sibling view's field).
  case foreignText
  /// A view inside another editor in the same window.
  case otherEditor
  /// The window, or a host view that is neither (`soleEditor`: this editor is the window's only one).
  case nobody(soleEditor: Bool)
}
