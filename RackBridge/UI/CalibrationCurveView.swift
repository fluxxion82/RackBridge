import SwiftUI

/// A calibration curve: cents against Linear 1 V/oct (the dashed zero line) over volts, drawn with `Canvas` from
/// `CurveScale` (UI/Core), with the volts and cents ranges as small labels. Used by the sweep, the result and the
/// library detail.
struct CalibrationCurveView: View {
  let points: [CurvePoint]
  /// The volts axis; nil fits it to the points.
  var volts: ClosedRange<Double>? = nil

  var body: some View {
    let scale = CurveScale(points: points, volts: volts)
    VStack(alignment: .leading, spacing: 2) {
      Canvas { ctx, size in
        func at(_ p: CurvePoint) -> CGPoint {
          CGPoint(x: scale.x(p.volts) * size.width, y: (1 - scale.y(p.cents)) * size.height)
        }
        ctx.stroke(Path(CGRect(origin: .zero, size: size)), with: .color(.secondary.opacity(0.4)), lineWidth: 1)
        if scale.cents.contains(0) {
          let y = (1 - scale.y(0)) * size.height
          var zero = Path()
          zero.move(to: CGPoint(x: 0, y: y))
          zero.addLine(to: CGPoint(x: size.width, y: y))
          ctx.stroke(zero, with: .color(.secondary), style: StrokeStyle(lineWidth: 1, dash: [4, 3]))
        }
        let ordered = CurveScale.drawingOrder(points)   // a retry is appended after higher steps
        guard let first = ordered.first else { return }
        var line = Path()
        line.move(to: at(first))
        for p in ordered.dropFirst() { line.addLine(to: at(p)) }
        ctx.stroke(line, with: .color(.accentColor), lineWidth: 1.5)
        for p in points {
          let c = at(p)
          ctx.fill(Path(ellipseIn: CGRect(x: c.x - 1.5, y: c.y - 1.5, width: 3, height: 3)), with: .color(.accentColor))
        }
      }
      .frame(height: 110)
      .accessibilityLabel("Calibration curve, \(points.count) points")
      HStack {
        Text(CalibrationText.volts(scale.volts.lowerBound))
        Spacer()
        Text(String(format: "%.0f to %.0f cents against Linear", scale.cents.lowerBound, scale.cents.upperBound))
        Spacer()
        Text(CalibrationText.volts(scale.volts.upperBound))
      }
      .font(.caption2)
      .monospacedDigit()
      .foregroundStyle(.secondary)
    }
  }
}
