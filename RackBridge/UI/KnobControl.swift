import AppKit
import SwiftUI

/// M6 (review A1): a knob with Live's conventions. Drag up or down (Shift or ⌘: fine, ⌘ as in Live); scroll over it
/// (a trackpad's momentum after the fingers lift is ignored: the knob does not coast); click it and press
/// ↑ / ↓ (Shift: ten steps); Option-click returns it to its default (the tick on its ring); double-click types a value
/// into the shared field (`NumericFieldView`). The name sits above, the readout with its unit below; the help tag gives
/// the range and the default. VoiceOver adjusts it a step at a time. A drag's edits go out at most every 1/30 s and the
/// final value on release (`EditCoalescer`); while it is held, and after it until a snapshot shows its value, it shows
/// its own value, so a stale 4 Hz snapshot never yanks it back (`HeldValue`). The editor's close flush ends a drag that is
/// still held (`PendingDrafts`: on VST3 the delegate goes before the views disappear). Drawn with a `Canvas`: SwiftUI on
/// macOS has no knob.
struct KnobControl: View {
  let title: String
  /// The snapshot's value.
  let value: Double
  let scale: KnobScale
  let format: NumericFormat
  var size: CGFloat = 36
  /// Extra help text after the range and the default (what the knob does).
  var help: String = ""
  let send: (Double) -> Void

  @EnvironmentObject private var state: RackBridgeState
  @Environment(\.isEnabled) private var enabled
  @State private var dragStart: Double?
  @State private var coalescer = EditCoalescer()
  @State private var held = HeldValue()
  @State private var typing = false
  @State private var scrollMonitor: Any?
  @State private var travel = ScrollTravel()
  @State private var anchor = KnobAnchor()
  @State private var flushToken: Int?
  @FocusState private var focused: Bool

  var body: some View {
    let shown = held.shown(snapshot: value, now: Date())
    VStack(spacing: 2) {
      Text(title).font(.caption2).foregroundStyle(enabled ? .secondary : .tertiary).fixedSize()
      KnobFace(position: scale.position(shown), defaultPosition: scale.position(scale.defaultValue),
               bipolar: scale.taper == .bipolar, enabled: enabled, focused: focused)
        .frame(width: size, height: size)
        .background(KnobAnchorView(anchor: anchor, onDetach: { stopScrolling() }))
        .contentShape(Circle())
        .focusable(enabled)
        .focused($focused)
        .focusEffectDisabled()   // the face draws its own ring
        .gesture(dragGesture)
        .simultaneousGesture(TapGesture(count: 2).onEnded { if enabled { typing = true } })
        .simultaneousGesture(TapGesture(count: 1).onEnded {
          guard enabled else { return }
          if NSEvent.modifierFlags.contains(.option) { discrete(scale.defaultValue) } else { focused = true }
        })
        .onKeyPress(.upArrow, phases: [.down, .repeat]) { press in
          discrete(scale.stepped(shown, by: press.modifiers.contains(.shift) ? 10 : 1))
          return .handled
        }
        .onKeyPress(.downArrow, phases: [.down, .repeat]) { press in
          discrete(scale.stepped(shown, by: press.modifiers.contains(.shift) ? -10 : -1))
          return .handled
        }
        .onHover { inside in inside && enabled ? startScrolling() : stopScrolling() }
      if typing {
        NumericFieldView(title: title, value: shown, format: format, width: max(size + 24, 56),
                         step: { scale.stepped($0, by: $1) }, autofocus: true,
                         commit: { discrete(scale.rounded($0)) }, onEnd: { typing = false })
          .controlSize(.mini)
      } else {
        Text(format.text(shown))
          .font(.system(size: 11))   // fable round 1 #8: the readout is the feedback while a hand is on the knob (11 pt; .caption is 10 on macOS)
          .monospacedDigit()
          .foregroundStyle(enabled ? .primary : .tertiary)
          .fixedSize()
      }
    }
    .help("\(title): \(format.text(scale.lower)) – \(format.text(scale.upper)), default \(format.text(scale.defaultValue)). Drag, scroll or ↑/↓ (Shift or ⌘: fine); double-click to type; Option-click for the default.\(help.isEmpty ? "" : " " + help)")
    .accessibilityElement(children: .ignore)
    .accessibilityLabel(title)
    .accessibilityValue(format.text(shown))
    .accessibilityAdjustableAction { direction in
      switch direction {
      case .increment: discrete(scale.stepped(shown, by: 1))
      case .decrement: discrete(scale.stepped(shown, by: -1))
      @unknown default: break
      }
    }
    .onChange(of: value) { _, v in
      if held.settled(snapshot: v, now: Date()) { held.clear() }
    }
    .onChange(of: enabled) { _, on in
      if !on { stopScrolling() }
    }
    .onAppear {
      if flushToken == nil { flushToken = state.pendingDrafts.register { finishDrag() } }
    }
    .onDisappear {
      stopScrolling()
      finishDrag()   // torn down mid-drag
      held.clear()
      if let token = flushToken { state.pendingDrafts.unregister(token) }
      flushToken = nil
    }
  }

  private var dragGesture: some Gesture {
    DragGesture(minimumDistance: 2)
      .onChanged { g in
        guard enabled else { return }
        let start = dragStart ?? held.shown(snapshot: value, now: Date())
        if dragStart == nil { dragStart = start }
        let v = scale.dragged(from: start, dy: -g.translation.height, fine: KnobControl.fine(NSEvent.modifierFlags))
        held.hold(v)
        if let s = coalescer.change(v, now: Date()) {
          send(s)
        } else {
          DispatchQueue.main.asyncAfter(deadline: .now() + coalescer.interval) {
            if let p = coalescer.tick(now: Date()) { send(p) }
          }
        }
      }
      .onEnded { _ in
        guard let v = held.value, dragStart != nil else { return }
        dragStart = nil
        release(v)
        if let s = coalescer.end(v) { send(s) }
      }
  }

  /// Shift (the owner's) or ⌘ (Live's) makes a drag or the wheel ten times finer.
  static func fine(_ flags: NSEvent.ModifierFlags) -> Bool { flags.contains(.shift) || flags.contains(.command) }

  /// Let go at `v`: the knob shows its own value until a snapshot shows it or the timeout passes; one redraw is
  /// scheduled at the timeout, so a refused edit or a snapshot that does not move gives way on time (fable round 1 #8).
  private func release(_ v: Double) {
    held.release(v, now: Date())
    DispatchQueue.main.asyncAfter(deadline: .now() + HeldValue.timeout + 0.05) {
      if held.settled(snapshot: value, now: Date()) { held.clear() }
    }
  }

  /// A drag still held when the view goes or the editor closes (the close flush, before the plug-in drops the delegate):
  /// its final value goes out now, the drag ends (its gesture's end then sends nothing), and the coalescer's scheduled
  /// tick finds nothing held back (Codex plan round 1 #12).
  private func finishDrag() {
    guard held.dragging, let v = held.value else { return }
    dragStart = nil
    release(v)
    if let last = coalescer.end(v) { send(last) }
  }

  /// A key, a scroll, a reset, a typed value or an accessibility step: one edit, sent at once.
  private func discrete(_ v: Double) {
    release(v)
    send(v)
  }

  /// The scroll wheel over the knob: SwiftUI on macOS has no scroll-wheel event for a plain view, so a local monitor
  /// lives while the pointer is over the knob and takes the wheel's events from the page's ScrollView meanwhile. It
  /// takes only an event in the knob's own window over the knob itself (`KnobAnchor`; any other passes on untouched: an
  /// overlapping window, the host's included, keeps its scrolling), and goes when the pointer leaves, the knob is
  /// disabled, leaves its window or disappears (Codex plan round 1 #11). Small deltas add up (`ScrollTravel`).
  private func startScrolling() {
    guard scrollMonitor == nil else { return }
    travel.reset()
    scrollMonitor = NSEvent.addLocalMonitorForEvents(matching: .scrollWheel) { e in
      guard anchor.contains(e) else { return e }
      guard e.momentumPhase.isEmpty else { return nil }   // a flick's coasting: taken from the page, not turned (fable #9)
      let dy = e.hasPreciseScrollingDeltas ? e.scrollingDeltaY / 10 : e.scrollingDeltaY
      guard dy != 0 else { return nil }
      let from = held.shown(snapshot: value, now: Date())
      if let v = travel.scroll(from, lines: dy, fine: KnobControl.fine(e.modifierFlags), scale: scale) { discrete(v) }
      return nil
    }
  }

  private func stopScrolling() {
    if let m = scrollMonitor { NSEvent.removeMonitor(m) }
    scrollMonitor = nil
  }
}

/// The knob face's own NSView (Codex plan round 1 #11), so the scroll monitor can tell an event over this knob in its
/// window from any other. Main thread only.
final class KnobAnchor {
  weak var view: NSView?

  /// `e` happened in the knob's window, over the knob.
  func contains(_ e: NSEvent) -> Bool {
    guard let v = view, let w = v.window, e.window === w else { return false }
    return v.bounds.contains(v.convert(e.locationInWindow, from: nil))
  }
}

/// A transparent view behind the knob face that hands `KnobAnchor` its NSView. It takes no clicks (they reach the
/// knob's gestures) and reports leaving its window (the editor closing: the monitor goes).
private struct KnobAnchorView: NSViewRepresentable {
  let anchor: KnobAnchor
  let onDetach: () -> Void

  func makeNSView(context: Context) -> AnchorView {
    let v = AnchorView()
    v.onDetach = onDetach
    anchor.view = v
    return v
  }

  func updateNSView(_ v: AnchorView, context: Context) {
    v.onDetach = onDetach
    anchor.view = v
  }

  final class AnchorView: NSView {
    var onDetach: (() -> Void)?
    override func hitTest(_ point: NSPoint) -> NSView? { nil }
    override func viewDidMoveToWindow() {
      super.viewDidMoveToWindow()
      if window == nil { onDetach?() }
    }
  }
}

/// The knob's face: a 270° ring with the value's arc (from the start, or from the top for a bipolar knob), a tick at the
/// default, a pointer, and a focus ring.
struct KnobFace: View {
  let position: Double
  let defaultPosition: Double
  let bipolar: Bool
  let enabled: Bool
  let focused: Bool

  var body: some View {
    Canvas { ctx, size in
      let r = min(size.width, size.height) / 2 - 3
      let c = CGPoint(x: size.width / 2, y: size.height / 2)
      // Angles in degrees, clockwise from the right (SwiftUI's y points down): the ring runs from 135° to 405°.
      func angle(_ p: Double) -> Angle { .degrees(135 + 270 * min(max(p, 0), 1)) }
      func point(_ p: Double, _ radius: CGFloat) -> CGPoint {
        let a = angle(p).radians
        return CGPoint(x: c.x + radius * CGFloat(cos(a)), y: c.y + radius * CGFloat(sin(a)))
      }
      var track = Path()
      track.addArc(center: c, radius: r, startAngle: angle(0), endAngle: angle(1), clockwise: false)
      ctx.stroke(track, with: .color(.secondary.opacity(0.3)), style: StrokeStyle(lineWidth: 3, lineCap: .round))
      let from = bipolar ? 0.5 : 0
      var arc = Path()
      arc.addArc(center: c, radius: r, startAngle: angle(min(from, position)), endAngle: angle(max(from, position)), clockwise: false)
      ctx.stroke(arc, with: .color(enabled ? .accentColor : .secondary.opacity(0.5)), style: StrokeStyle(lineWidth: 3, lineCap: .round))
      var tick = Path()
      tick.move(to: point(defaultPosition, r + 2))
      tick.addLine(to: point(defaultPosition, r - 4))
      ctx.stroke(tick, with: .color(.secondary), lineWidth: 1)
      var pointer = Path()
      pointer.move(to: c)
      pointer.addLine(to: point(position, r - 2))
      ctx.stroke(pointer, with: .color(enabled ? .primary : .secondary), style: StrokeStyle(lineWidth: 2, lineCap: .round))
      if focused {
        ctx.stroke(Path(ellipseIn: CGRect(x: 0.5, y: 0.5, width: size.width - 1, height: size.height - 1)),
                   with: .color(.accentColor.opacity(0.6)), lineWidth: 1.5)
      }
    }
  }
}
