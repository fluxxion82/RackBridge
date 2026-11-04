import Foundation

/// Shortens a title in the middle to fit a width ("Silent Way c…cond run 202"), keeping the end that tells default
/// table names apart (C28). A macOS `Menu` label is drawn by a pop-up button that truncates at the end whatever
/// `truncationMode` says, so the table menu shortens its title itself. `width` measures a string in points.
enum MiddleTruncation {
  static let ellipsis = "\u{2026}"

  static func fit(_ s: String, maxWidth: Double, width: (String) -> Double) -> String {
    guard width(s) > maxWidth else { return s }
    let chars = Array(s)
    // The longest head + tail (head one longer when odd) that fits with the ellipsis between them.
    var lo = 0, hi = chars.count - 1, best = ellipsis
    while lo <= hi {
      let keep = (lo + hi) / 2
      let head = (keep + 1) / 2, tail = keep / 2
      let t = String(chars[0..<head]) + ellipsis + String(chars[(chars.count - tail)...])
      if width(t) <= maxWidth { best = t; lo = keep + 1 } else { hi = keep - 1 }
    }
    return best
  }
}
