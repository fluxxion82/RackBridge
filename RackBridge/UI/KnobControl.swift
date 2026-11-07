import AppKit
import SwiftUI

/// M6 (review A1): a knob with Live's conventions. Drag up or down (Shift or ⌘: fine, ⌘ as in Live; pressed or
/// released mid-drag, the speed changes from there, `KnobDrag`); scroll over it (the hand's direction, natural scrolling
/// or not; a trackpad's momentum after the fingers lift is ignored: the knob does not coast; a scroll of the page that
/// carries the knob under the pointer stays the page's, `KnobWheel`); click it and press ↑ / ↓ (Shift: ten steps);
/// Option-click returns it to its default (the tick on its ring); double-click types a value into the shared field
/// (`NumericFieldView`; Return applies it and closes the field). The name sits above, the readout with its unit below,
/// in a column of fixed width; the help tag gives the range and the default. VoiceOver adjusts it a step at a time. A
/// drag's edits go out at most every 1/30 s and the final value on release (`EditCoalescer`); while it is held, and
/// after it until a snapshot shows its value, it shows its own value, so a stale 4 Hz snapshot never yanks it back
/// (`HeldValue`). The editor's close flush ends a drag that is still held (`PendingDrafts`: on VST3 the delegate goes
/// before the views disappear). The face is a button's label, so the click that activates a window that is not key
/// reaches it (fix A, review 1-5 #2: SwiftUI gives that click only to a control). Drawn with a `Canvas`: SwiftUI on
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
  /// M6 (design §11, review B3): the readout in red (a route that clipped within the last second).
  var alert = false
  /// Fix D (Codex gate 4 #1): what the value's unit depends on (a route's destination, pitch mode, source and polarity).
  /// When it changes, what the knob holds in the old unit goes: the held value, a drag's held-back edit (the drag goes on
  /// from the new value), an open type-in and its draft (never applied in the new unit).
  var context = ""
  let send: (Double) -> Void

  @EnvironmentObject private var state: RackBridgeState
  @Environment(\.isEnabled) private var enabled
  @Environment(\.editEpoch) private var epoch
  @Environment(\.restoreEpoch) private var restoreEpoch
  @State private var drag: KnobDrag?
  /// Fix E (Codex gate 5 #3): true while SwiftUI runs the drag gesture; it resets on its own when SwiftUI cancels the
  /// gesture, which then calls no `onEnded`.
  @GestureState private var gestureActive = false
  /// A drag that a state load cut off (`abandonEdits`): it sends nothing more until it is released.
  @State private var abandoned = false
  @State private var coalescer = EditCoalescer()
  @State private var held = HeldValue()
  @State private var typing = false
  /// The `context` the type-in opened in: its draft applies only while that holds.
  @State private var typedIn = ""
  @State private var scrollMonitor: Any?
  @State private var travel = ScrollTravel()
  @State private var wheelGate = KnobWheel()
  /// Fix E (review 17-18 #7): the wheel's steps of one gesture are one undo step; the editor's gesture id it opened.
  @State private var wheelGroup = WheelGrouping()
  @State private var wheelGesture: Int?
  @State private var anchor = KnobAnchor()
  @State private var live = KnobLive()
  @State private var flushToken: Int?
  @FocusState private var focused: Bool

  var body: some View {
    let shown = held.shown(snapshot: value, now: Date())
    let _ = { live.value = value; live.scale = scale; live.send = send; live.enabled = enabled }()   // read by later closures
    VStack(spacing: 2) {
      Text(title).font(.caption2).foregroundStyle(enabled ? .secondary : .tertiary).fixedSize()
      Button(action: {}) {
        KnobFace(position: scale.position(shown), defaultPosition: scale.position(scale.defaultValue),
                 bipolar: scale.isBipolar, enabled: enabled, focused: focused)
          .frame(width: size, height: size)
          .background(KnobAnchorView(anchor: anchor, title: title, onDetach: { stopScrolling() }))
          .contentShape(Circle())
      }
      .buttonStyle(LabelOnlyButtonStyle())
      .focusable(enabled)
      .focused($focused)
      .focusEffectDisabled()   // the face draws its own ring
      .simultaneousGesture(dragGesture)
      .simultaneousGesture(TapGesture(count: 2).onEnded {
        guard enabled else { return }
        focused = false   // fix H6: the type-in takes the keyboard; the knob's focus must not race it
        typedIn = context
        typing = true
      })
      .simultaneousGesture(TapGesture(count: 1).onEnded {
        // Fix H6: the second click of a double-click (or any click while the type-in is open) does not focus the knob.
        // Review M1: `clickCount` only from a mouse event (AppKit raises on any other; inside Live the current event may
        // be the last key), and the focus a main-queue turn later, skipped when the double tap has opened the type-in
        // meanwhile (whichever of the two taps SwiftUI ends first).
        // Fix I2: a second click only when the press before it was on this knob (a quick click on another knob is
        // counted 2 by AppKit; it was dropped, so quick Option-clicks reset only the first knob).
        guard enabled, !typing, !KnobControl.secondClick(on: anchor.view) else { return }
        if KnobControl.gestureFlags().contains(.option) {
          discrete(scale.defaultValue)
        } else {
          DispatchQueue.main.async {
            guard !typing else { return }
            if let w = anchor.view?.window, !w.isKeyWindow { w.makeKey() }   // ↑ / ↓ come here, not to the host
            focused = true
          }
        }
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
        // Fix H6: an AppKit field that takes the keyboard itself (the SwiftUI field's focus lost to the knob's in Live).
        KnobTypeInField(title: title, value: shown, format: format, width: max(size + 24, 56),
                        step: { scale.stepped($0, by: $1) },
                        commit: { v in if typedIn == context { discrete(scale.typed(v)) } },   // round 3: past the ring
                        onEnd: { typing = false })
      } else {
        Text(format.text(shown))
          .font(.system(size: 11))   // fable round 1 #8: the readout is the feedback while a hand is on the knob (11 pt; .caption is 10 on macOS)
          .monospacedDigit()
          .foregroundStyle(alert ? AnyShapeStyle(Color.red) : enabled ? AnyShapeStyle(.primary) : AnyShapeStyle(.tertiary))
          .fixedSize()
      }
    }
    .frame(width: max(size + 24, 56))   // review 1-5 #7: the type-in's width; a readout's width never moves the knobs beside it
    .help("\(title): \(format.text(scale.lower)) – \(format.text(scale.upper)), default \(format.text(scale.defaultValue))\(scale.typedUpper > scale.upper ? "; type up to \(format.text(scale.typedUpper))" : ""). Drag, scroll or ↑/↓ (Shift or ⌘: fine); double-click to type; Option-click for the default.\(help.isEmpty ? "" : " " + help)")
    .accessibilityElement(children: typing ? .contain : .ignore)   // review 1-5 #10: an open type-in stays reachable
    .accessibilityLabel(title)
    .accessibilityValue(format.text(shown))
    .accessibilityAdjustableAction { direction in
      guard enabled else { return }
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
      if !on {
        stopScrolling()
        dragGone()   // disabled mid-drag: the drag ends here
      }
    }
    .onChange(of: gestureActive) { _, active in
      if !active { dragGone() }   // after onEnded this finds nothing; after a cancel it ends the drag
    }
    .onChange(of: context) { _, _ in
      coalescer = EditCoalescer()   // a held-back edit of the old unit: its tick finds nothing
      held.clear()
      if drag != nil {
        drag?.rebase(value)
        held.hold(value)
      }
      typing = false   // the type-in goes; its draft (typed in the old unit) is dropped by `typedIn`
    }
    .onChange(of: epoch) { _, _ in abandonEdits() }
    .onChange(of: restoreEpoch) { _, _ in
      // Fix E (review 17-18 #4): an undo or redo was applied: the value held after a release is no longer what the knob
      // should show (the snapshot that acknowledged the restore is); a drag in progress keeps its own.
      if !held.dragging {
        held.clear()
        coalescer = EditCoalescer(interval: coalescer.interval)
      }
    }
    .onAppear {
      anchor.onWheel = { e, lines, fine in wheel(e, lines: lines, fine: fine) }
      if flushToken == nil { flushToken = state.pendingDrafts.register { finishDrag() } }
    }
    .onDisappear {
      stopScrolling()
      finishDrag()   // torn down mid-drag
      held.clear()
      anchor.onWheel = nil   // it holds this view, whose state holds the anchor
      if let token = flushToken { state.pendingDrafts.unregister(token) }
      flushToken = nil
    }
  }

  private var dragGesture: some Gesture {
    DragGesture(minimumDistance: 2)
      .updating($gestureActive) { _, active, _ in active = true }
      .onChanged { g in
        guard enabled, !abandoned else { return }
        if drag == nil { state.beginEditGesture() }   // the drag's edits of this field are one undo step (Codex plan round 1 #8)
        var d = drag ?? KnobDrag(from: held.shown(snapshot: value, now: Date()))
        let v = d.moved(dy: -g.translation.height, fine: KnobControl.fine(KnobControl.gestureFlags()), scale: scale)
        drag = d
        held.hold(v)
        if let s = coalescer.change(v, now: Date()) {
          send(s)
        } else {
          DispatchQueue.main.asyncAfter(deadline: .now() + coalescer.interval) {
            if let p = coalescer.tick(now: Date()) { live.send(p) }
          }
        }
      }
      .onEnded { _ in
        abandoned = false
        guard let v = held.value, drag != nil else { return }
        drag = nil
        release(v)
        if let s = coalescer.end(v) { send(s) }
        state.endEditGesture()
      }
  }

  /// The click being handled is the second (or later) of a multiple click on `face`: from the current event only when it
  /// is one of the left button's (`clickCount` raises on any other event type), and (fix I2) only when the press before
  /// it landed on `face` (`PointerDownRecorder.pressBeforeWasOn`; the count alone where no editor noted the presses).
  static func secondClick(on face: NSView?) -> Bool {
    guard let e = NSApp.currentEvent, [.leftMouseDown, .leftMouseUp].contains(e.type), e.clickCount >= 2 else { return false }
    guard let face, let sameKnob = PointerDownRecorder.pressBeforeWasOn(face) else { return true }
    return sameKnob
  }

  /// Shift (the owner's) or ⌘ (Live's) makes a drag or the wheel ten times finer.
  static func fine(_ flags: NSEvent.ModifierFlags) -> Bool { flags.contains(.shift) || flags.contains(.command) }

  /// The modifier keys of the click or drag being handled (`GestureModifiers`): the current event's when it is one of
  /// the left button's (a synthetic event's flags reach only the event, never `NSEvent.modifierFlags`), else the
  /// keyboard's state. The wheel reads its own event's flags (`startScrolling`).
  static func gestureFlags() -> NSEvent.ModifierFlags {
    let e = NSApp.currentEvent
    let mouse = e.map { [.leftMouseDown, .leftMouseDragged, .leftMouseUp].contains($0.type) } ?? false
    return GestureModifiers.flags(event: e?.modifierFlags, eventIsMouse: mouse, global: NSEvent.modifierFlags)
  }

  /// Let go at `v`: the knob shows its own value until a snapshot shows it or the timeout passes; one redraw is
  /// scheduled at the timeout, so a refused edit or a snapshot that does not move gives way on time (fable round 1 #8).
  private func release(_ v: Double) {
    held.release(v, now: Date())
    DispatchQueue.main.asyncAfter(deadline: .now() + HeldValue.timeout + 0.05) { [live] in
      if held.settled(snapshot: live.value, now: Date()) { held.clear() }
    }
  }

  /// A drag still held when the view goes or the editor closes (the close flush, before the plug-in drops the delegate):
  /// its final value goes out now, the drag ends (its gesture's end then sends nothing), and the coalescer's scheduled
  /// tick finds nothing held back (Codex plan round 1 #12).
  private func finishDrag() {
    guard held.dragging, let v = held.value else { return }
    drag = nil
    release(v)
    if let last = coalescer.end(v) { live.send(last) }
    state.endEditGesture()
  }

  /// Fix E (Codex gate 5 #3): the drag gesture is over without `onEnded` (SwiftUI cancelled it) or the knob was disabled
  /// mid-drag: the drag ends as the close flush ends it (its last value goes out, its undo step closes, the coalescer's
  /// tick finds nothing), and a drag a state load cut off stops being abandoned, so the next one is taken.
  private func dragGone() {
    finishDrag()
    if drag != nil {
      drag = nil
      state.endEditGesture()
    }
    abandoned = false
  }

  /// A state load (the editor's `editEpoch` moved, Codex plan round 1 #3): what the knob holds belongs to the settings
  /// before it. The held value and a value the coalescer holds back are dropped unsent (the scheduled tick then finds
  /// nothing), and a drag in progress sends nothing more until it is released (unlike a change of `context`, where the
  /// drag goes on in the new unit: here the value it started from was overwritten by the load). An open type-in's draft
  /// is the field's to drop (`NumericFieldView`). The close flush, the timers and the scroll monitor send through `live`,
  /// refreshed at each render with the new origin, so nothing needs remaking (fix A).
  private func abandonEdits() {
    if drag != nil {
      abandoned = true
      state.endEditGesture()
    }
    drag = nil
    held.clear()
    coalescer = EditCoalescer(interval: coalescer.interval)
  }

  /// A key, a scroll, a reset, a typed value or an accessibility step: one edit, sent at once.
  private func discrete(_ v: Double) {
    release(v)
    live.send(v)
  }

  /// The scroll wheel over the knob: SwiftUI on macOS has no scroll-wheel event for a plain view, so a local monitor
  /// lives while the pointer is over the knob and takes the wheel's events from the page's ScrollView meanwhile. It
  /// takes only an event in the knob's own window over the knob itself (`KnobAnchor`; any other passes on untouched: an
  /// overlapping window, the host's included, keeps its scrolling), and of those only what `KnobWheel` gives the knob
  /// (a page scroll that carried the knob under the pointer stays the page's); it goes when the pointer leaves, the knob
  /// is disabled, leaves its window or disappears (Codex plan round 1 #11). Small deltas add up (`ScrollTravel`).
  private func startScrolling() {
    guard scrollMonitor == nil else { return }
    travel.reset()
    wheelGate = KnobWheel(hoverAt: NSEvent.mouseLocation, time: ProcessInfo.processInfo.systemUptime)
    scrollMonitor = NSEvent.addLocalMonitorForEvents(matching: .scrollWheel) { [anchor] e in
      guard anchor.contains(e), let wheel = anchor.onWheel else { return e }
      let lines = KnobWheel.lines(deltaX: e.scrollingDeltaX, deltaY: e.scrollingDeltaY, precise: e.hasPreciseScrollingDeltas,
                                  inverted: e.isDirectionInvertedFromDevice)
      return wheel(KnobWheel.Event(e), lines, KnobControl.fine(e.modifierFlags)) ? nil : e
    }
  }

  /// One wheel event over the face, `lines` up; true: taken from the page. The monitor that calls it was made when the
  /// pointer arrived, so what it reads of the knob comes from `live` (fix A, Codex gate 1 #1: a value kept from then
  /// repeated the first step after every snapshot).
  private func wheel(_ e: KnobWheel.Event, lines: Double, fine: Bool) -> Bool {
    guard live.enabled, let scale = live.scale else { return false }
    let verdict = wheelGate.take(e)
    let now = ProcessInfo.processInfo.systemUptime
    switch wheelGroup.take(e, verdict, now: now) {
    case .begin:
      state.beginEditGesture()
      wheelGesture = state.core.gesture
    case .end: endWheelGroup()
    case .none: break
    }
    if e.phase == .none, wheelGroup.open {
      let group = wheelGroup.group
      DispatchQueue.main.asyncAfter(deadline: .now() + WheelGrouping.idle + 0.02) {
        if wheelGroup.idleEnds(now: ProcessInfo.processInfo.systemUptime, group: group) { endWheelGroup() }
      }
    }
    switch verdict {
    case .pass: return false
    case .swallow: return true
    case .turn:
      let from = held.shown(snapshot: live.value, now: Date())
      if lines != 0, let v = travel.scroll(from, lines: lines, fine: fine, scale: scale) { discrete(v) }
      return true
    }
  }

  private func stopScrolling() {
    if let m = scrollMonitor { NSEvent.removeMonitor(m) }
    scrollMonitor = nil
    if wheelGroup.stop() { endWheelGroup() }
  }

  /// Closes the undo step the wheel opened, unless a drag has opened another since.
  private func endWheelGroup() {
    if let g = wheelGesture, state.core.gesture == g { state.endEditGesture() }
    wheelGesture = nil
  }
}

/// A knob's inputs as of its last render (fix A, Codex gate 1 #1, review 1-5 #1). A closure made earlier (the scroll
/// monitor, made when the pointer arrived; the timers; the close flush) keeps the view value it was made from, so it
/// reads the value, the scale, `send` (its edit origin) and whether the knob is enabled here, as the close flush reads
/// `CurrentReadout`. Main thread only.
final class KnobLive {
  var value = 0.0
  var scale: KnobScale?
  var send: (Double) -> Void = { _ in }
  var enabled = false
}

/// A button drawn as its label alone (no pressed dimming): the button only makes a custom view a control, so the click
/// that activates a window that is not key reaches its gestures (the knob's face; review 1-5 #2).
struct LabelOnlyButtonStyle: ButtonStyle {
  func makeBody(configuration: Configuration) -> some View { configuration.label }
}

extension KnobWheel.Event {
  /// A scroll-wheel event's phase, coasting, pointer (screen points) and time.
  init(_ e: NSEvent) {
    let phase: KnobWheel.Phase
    if e.phase.contains(.mayBegin) {
      phase = .mayBegin
    } else if e.phase.contains(.began) {
      phase = .began
    } else if e.phase.contains(.changed) || e.phase.contains(.stationary) {
      phase = .changed
    } else if e.phase.contains(.ended) || e.phase.contains(.cancelled) {
      phase = .ended
    } else {
      phase = .none
    }
    self.init(phase: phase, momentum: !e.momentumPhase.isEmpty,
              location: e.window.map { $0.convertPoint(toScreen: e.locationInWindow) } ?? NSEvent.mouseLocation,
              time: e.timestamp)
  }
}

/// M6 (Codex plan round 1 #3): the state-load count the editor shows (`Snapshot.stateLoads`, set at the page root). A
/// knob or a numeric field drops what it holds unsent when it moves: a typed draft, a held value, a drag's held-back
/// value belong to the settings before the load.
private struct EditEpochKey: EnvironmentKey {
  static let defaultValue = 0
}

extension EnvironmentValues {
  var editEpoch: Int {
    get { self[EditEpochKey.self] }
    set { self[EditEpochKey.self] = newValue }
  }

  /// Fix E (review 17-18 #4): the last restore the plug-in acknowledged (`Snapshot.restoreSerial`, set at the page root):
  /// on a change the knobs drop a value they hold after a release, so an undo inside the held value's second shows at once.
  var restoreEpoch: Int {
    get { self[RestoreEpochKey.self] }
    set { self[RestoreEpochKey.self] = newValue }
  }
}

private struct RestoreEpochKey: EnvironmentKey {
  static let defaultValue = 0
}

/// The knob face's own NSView (Codex plan round 1 #11), so the scroll monitor can tell an event over this knob in its
/// window from any other. Main thread only.
final class KnobAnchor {
  weak var view: NSView?
  /// The knob's handling of one wheel event over its face (its travel in lines, fine); true: taken from the page.
  /// Set while the knob is mounted (the layout harness calls it directly: it cannot hover offscreen).
  var onWheel: ((KnobWheel.Event, Double, Bool) -> Bool)?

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
  let title: String
  let onDetach: () -> Void

  func makeNSView(context: Context) -> KnobAnchorNSView {
    let v = KnobAnchorNSView()
    updateNSView(v, context: context)
    return v
  }

  func updateNSView(_ v: KnobAnchorNSView, context: Context) {
    v.onDetach = onDetach
    v.anchor = anchor
    v.title = title
    anchor.view = v
  }
}

/// The knob face's NSView (`KnobAnchorView`); the layout harness finds a knob's frame, its name and its anchor through it.
final class KnobAnchorNSView: NSView {
  var onDetach: (() -> Void)?
  var anchor: KnobAnchor?
  /// The knob's name ("Phase", "Depth"): the layout harness picks a knob by it (fix D, Codex gate 4 #2).
  var title = ""
  override func hitTest(_ point: NSPoint) -> NSView? { nil }
  override func viewDidMoveToWindow() {
    super.viewDidMoveToWindow()
    if window == nil { onDetach?() }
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
