import AppKit
import UniformTypeIdentifiers

/// The calibration tables page's Import…: an open panel for one Silent Way calibration file, then an alert asking for its
/// name in the library (pre-filled with the file name without extension). Both run modally on the main thread
/// (`runModal`): a plug-in window may run a modal panel inside the host, while a sheet would need the host's own
/// window. The name rules are the plug-in's (`CalibrationLibrary::validName`); a refused import comes back as the
/// snapshot's `commandError` and shows as a notice.
@MainActor
enum CalibrationImportPrompt {
  /// The chosen file's absolute path and the library name; nil when either step is cancelled or the name is
  /// empty or blank.
  static func run() -> (path: String, name: String)? {
    let panel = NSOpenPanel()
    panel.allowedContentTypes = [.plainText]
    panel.canChooseFiles = true
    panel.canChooseDirectories = false
    panel.allowsMultipleSelection = false
    panel.message = "Choose a Silent Way calibration file"
    guard panel.runModal() == .OK, let url = panel.url else { return nil }

    let field = NSTextField(frame: NSRect(x: 0, y: 0, width: 260, height: 24))
    field.stringValue = url.deletingPathExtension().lastPathComponent
    let alert = NSAlert()
    alert.messageText = "Name in the library"
    alert.informativeText = url.lastPathComponent
    alert.addButton(withTitle: "Import")
    alert.addButton(withTitle: "Cancel")
    alert.accessoryView = field
    alert.layout()
    alert.window.initialFirstResponder = field
    guard alert.runModal() == .alertFirstButtonReturn else { return nil }

    let name = field.stringValue.trimmingCharacters(in: CharacterSet(charactersIn: " \t"))
    guard !name.trimmingCharacters(in: .whitespacesAndNewlines).isEmpty else { return nil }
    return (path: url.path(percentEncoded: false), name: name)
  }
}
