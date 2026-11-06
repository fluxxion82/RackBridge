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
    XCTAssertTrue(EditKeyAction.goesToHistory(.undo, editingField: false))
    XCTAssertTrue(EditKeyAction.goesToHistory(.redo, editingField: false))
    XCTAssertFalse(EditKeyAction.goesToHistory(.undo, editingField: true), "a field's undo stays consumed")
    XCTAssertFalse(EditKeyAction.goesToHistory(.paste, editingField: false))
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
