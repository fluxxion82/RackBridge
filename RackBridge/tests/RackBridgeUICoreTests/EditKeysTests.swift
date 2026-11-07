import XCTest
@testable import RackBridgeUICore

final class EditKeysTests: XCTestCase {
  private func action(_ c: String?, command: Bool = true, shift: Bool = false, option: Bool = false,
                      control: Bool = false) -> EditKeyAction? {
    EditKeyAction.action(characters: c, command: command, shift: shift, option: option, control: control)
  }

  func testTheEditMenuShortcuts() {
    XCTAssertEqual(action("x"), .cut)
    XCTAssertEqual(action("c"), .copy)
    XCTAssertEqual(action("v"), .paste)
    XCTAssertEqual(action("a"), .selectAll)
    XCTAssertEqual(action("z"), .undo)
    XCTAssertEqual(action("z", shift: true), .redo)
    XCTAssertEqual(action("Z", shift: true), .redo, "with Shift the key may come upper case")
    XCTAssertEqual(action("V"), .paste, "Caps Lock")
  }

  /// M6 (design §10.2): undo and redo go to the editor's history unless a field is being edited.
  func testUndoGoesToTheHistoryOutsideAField() {
    XCTAssertTrue(EditKeyAction.goesToHistory(.undo, focus: .own))
    XCTAssertTrue(EditKeyAction.goesToHistory(.redo, focus: .own))
    XCTAssertTrue(EditKeyAction.goesToHistory(.undo, focus: .ownField(editable: false)), "selectable text of ours")
    XCTAssertFalse(EditKeyAction.goesToHistory(.undo, focus: .ownField(editable: true)), "a field's undo stays consumed")
    XCTAssertFalse(EditKeyAction.goesToHistory(.paste, focus: .own))
  }

  /// Fix E (Codex gate 5 #2): an editable text of the host or a sibling view, or another editor in the window, keeps ⌘Z;
  /// a focus that is nobody's goes to the history only in a window holding this editor alone.
  func testUndoOutsideTheEditorStaysWhereTheFocusIs() {
    XCTAssertFalse(EditKeyAction.goesToHistory(.undo, focus: .foreignText))
    XCTAssertFalse(EditKeyAction.goesToHistory(.redo, focus: .otherEditor))
    XCTAssertTrue(EditKeyAction.goesToHistory(.undo, focus: .nobody(soleEditor: true)))
    XCTAssertFalse(EditKeyAction.goesToHistory(.undo, focus: .nobody(soleEditor: false)))
  }

  /// Fix I1 (recheck of fix H): Escape with the keyboard on a view of the editor that is no box being edited (a knob a drag
  /// or a click focused, selectable text) frees it, so the window gets Escape as it does before any knob is touched.
  func testEscapeOutsideABoxFreesTheEditorsFocus() {
    XCTAssertTrue(EditKeyAction.escapeFreesFocus(.own), "a knob's focus")
    XCTAssertTrue(EditKeyAction.escapeFreesFocus(.ownField(editable: false)), "selectable text of ours")
    XCTAssertFalse(EditKeyAction.escapeFreesFocus(.ownField(editable: true)), "a box being edited takes Escape itself")
    XCTAssertFalse(EditKeyAction.escapeFreesFocus(.foreignText))
    XCTAssertFalse(EditKeyAction.escapeFreesFocus(.otherEditor))
    XCTAssertFalse(EditKeyAction.escapeFreesFocus(.nobody(soleEditor: true)))
  }

  func testEverythingElseIsLeftToTheHost() {
    XCTAssertNil(action("v", command: false), "plain typing")
    XCTAssertNil(action("v", shift: true), "Shift-Cmd-V")
    XCTAssertNil(action("v", option: true))
    XCTAssertNil(action("c", control: true))
    XCTAssertNil(action("s"), "Cmd-S is the host's")
    XCTAssertNil(action("q"))
    XCTAssertNil(action(nil))
    XCTAssertNil(action(""))
    XCTAssertNil(action("vv"))
  }

  func testEscapeAloneCancelsTheField() {
    XCTAssertEqual(action("\u{1B}", command: false), .cancel, "Live closes its plug-in window on Escape")
    XCTAssertNil(action("\u{1B}"), "Cmd-Escape is the host's")
    XCTAssertNil(action("\u{1B}", command: false, shift: true))
    XCTAssertNil(action("\u{1B}", command: false, option: true))
    XCTAssertNil(action("\u{1B}", command: false, control: true))
  }
}
