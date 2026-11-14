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
}
