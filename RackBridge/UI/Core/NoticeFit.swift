import Foundation

/// The header's notices within their height (instance-and-rack phase E; `NoticeStack` lays them out with it). 0.2.1's rule
/// stays: the list never takes more than its height, and a text cut short keeps its whole text in its tooltip. New: a
/// cut never hides a button (Show, Restart audio).
enum NoticeFit {
  /// Each row's height, top to bottom, nil for a row left out. `full`: the row with its whole text at the width given;
  /// `least`: its one-line height (its icon, one line of text, its button); `keeps`: it carries a button. Every row whole
  /// when all fit in `maxHeight`; otherwise the rows with a button are taken first, then the others, each group top to
  /// bottom, each row at its least height while it fits; the height left then lengthens the rows taken, in the same
  /// order, up to their whole text.
  static func heights(full: [Double], least: [Double], keeps: [Bool], maxHeight: Double, spacing: Double) -> [Double?] {
    let n = full.count
    if full.reduce(0, +) + spacing * Double(max(0, n - 1)) <= maxHeight { return full }
    let order = (0..<n).filter { keeps[$0] } + (0..<n).filter { !keeps[$0] }
    var out = [Double?](repeating: nil, count: n)
    var used = 0.0
    var count = 0
    for i in order {
      let h = min(least[i], full[i])
      let add = h + (count > 0 ? spacing : 0)
      guard used + add <= maxHeight else { continue }
      out[i] = h
      used += add
      count += 1
    }
    var left = maxHeight - used
    for i in order where left > 0 {
      guard let h = out[i] else { continue }
      let grow = min(full[i] - h, left)
      out[i] = h + grow
      left -= grow
    }
    return out
  }

  /// The rows' heights with the "and N more" line: every row whole and no line when all fit; when a row is left out, the
  /// line (`hint` pt, `spacing` above it) is counted inside `maxHeight` and the rows are fitted in what is left, so the line
  /// never pushes a row with a button out. `hint` nil: no line (`heights`).
  struct Plan: Equatable {
    var heights: [Double?]
    var hintShown: Bool
  }
  static func plan(full: [Double], least: [Double], keeps: [Bool], maxHeight: Double, spacing: Double, hint: Double?) -> Plan {
    let plain = heights(full: full, least: least, keeps: keeps, maxHeight: maxHeight, spacing: spacing)
    guard plain.contains(where: { $0 == nil }), let hint else { return Plan(heights: plain, hintShown: false) }
    return Plan(heights: heights(full: full, least: least, keeps: keeps, maxHeight: maxHeight - hint - spacing, spacing: spacing),
                hintShown: true)
  }

  /// The one-line heights the model assumes for a notice's row (its icon, one caption line), a row with a small button and the
  /// "and N more" line, as macOS draws them (measured 16, 20 and 13 pt; the layout harness checks them against the layout,
  /// and `NoticeStack` shows the line only when its own measures leave out as many rows).
  static let lineHeight = 16.0, buttonRowHeight = 20.0, hintHeight = 13.0

  /// The rows the cut leaves out, by index (the layout leaves out the same rows when its measures are these). Whether a row
  /// is left out does not depend on the width: a row is lengthened beyond its one line only with height to spare, so the
  /// rows left out are those that do not fit at their one-line heights, and the model needs no layout pass to know them.
  static func leftOut(keeps: [Bool], maxHeight: Double, spacing: Double) -> [Int] {
    let one = keeps.map { $0 ? buttonRowHeight : lineHeight }
    let p = plan(full: one, least: one, keeps: keeps, maxHeight: maxHeight, spacing: spacing, hint: hintHeight)
    return p.hintShown ? p.heights.indices.filter { p.heights[$0] == nil } : []
  }
}
