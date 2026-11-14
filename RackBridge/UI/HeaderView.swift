import SwiftUI
#if canImport(AppKit)
import AppKit
#endif

/// A push button's title width in points at the system font: what `Place.backTitle` fits the label to.
enum ButtonTitle {
  static func width(_ s: String) -> Double {
    #if canImport(AppKit)
    return Double((s as NSString).size(withAttributes: [.font: NSFont.systemFont(ofSize: NSFont.systemFontSize)]).width)
    #else
    return Double(s.count) * 7.5
    #endif
  }
}

/// The instance level's header (instance-and-rack §2.1): label (the field shows the effective label: the track name
/// while it follows the track), role (live: sends `setRole`), the Rack button; under them the bridge's state and the
/// notices that apply (`Notices.list`). A snapshot that cannot be read replaces the status with the decode error, hides
/// the (stale) notices and disables the row until a readable one arrives. Three plain rows: the Rack button sits on
/// the first, so the status and notices below never move it.
struct InstanceHeader: View {
  @EnvironmentObject var state: RackBridgeState
  @FocusState private var labelFocused: Bool

  var body: some View {
    VStack(alignment: .leading, spacing: 8) {
      HStack(spacing: 8) {
        TextField("Label", text: labelText, prompt: Text("Track name"))
          .textFieldStyle(.roundedBorder)
          .focused($labelFocused)
          .onSubmit { state.commitLabel() }
          .frame(minWidth: 120, maxWidth: 200)
          .help("Shown to other instances next to the ports this one holds. The track name until you type one; clear the field to follow the track name again.")
        Spacer(minLength: 4)
        Picker("Role", selection: Binding(get: { state.snapshot?.instance.role ?? "clock" },
                                          set: { state.setRole($0) })) {
          ForEach(Choices.roles) { Text($0.title).tag($0.id) }
        }
        .fixedSize()
        .help("What this instance sends: Live's clock, MIDI notes as pitch and gate CV, eight automatable CV outputs, or a mix of the inputs onto chosen outputs. The other roles' settings are kept.")
        // Phase D: a dot while the setup draft is not applied (design §2.3); an overlay, so the button never moves.
        let draft = state.rackBar != nil
        Button("Rack") { state.go(.rack) }
          .fixedSize()
          .overlay(alignment: .topTrailing) {
            if draft {
              Circle().fill(Color.orange).frame(width: 7, height: 7).offset(x: 2, y: -2)
                .allowsHitTesting(false).accessibilityHidden(true)
            }
          }
          .help("The audio interface, its modules and their jacks: who uses each jack, its test level and trims. Shared by every RackBridge in this Live set's process."
                + (draft ? " The setup draft is not applied: Rack shows it." : ""))
          .accessibilityValue(draft ? "setup draft not applied" : "")
      }
      .disabled(!state.editable)
      InstanceStatus()
      NoticeList()
    }
    .padding(12)
    .onChange(of: labelFocused) { _, focused in
      if !focused { state.commitLabel() }
    }
    .onDisappear { state.commitLabel() }   // the field goes with the level (Rack): a typed label is committed, as a field's commit
  }

  /// The field shows the effective label: the track name while the label follows the track, the pinned text
  /// otherwise. A draft being typed always wins; typed text pins a label, and clearing the field and committing
  /// hands it back to the track name.
  /// Text equal to the shown label is no draft: the field editor writes its text back after the focus loss (after
  /// the commit), which would otherwise leave a stale draft on screen while the label follows a renamed track.
  private var labelText: Binding<String> {
    Binding(get: { state.labelDraft ?? (state.snapshot?.instance.label ?? "") },
            set: { state.labelDraft = $0 == (state.snapshot?.instance.label ?? "") ? nil : $0 })
  }
}

/// The bridge's state on the instance level (§2.1): a green dot and "Playing" while it runs; otherwise a red (error,
/// lost) or grey dot and today's whole line (`StatusText.instanceLine`), wrapping onto up to four lines so a reason with
/// its remedy reads whole at 396 pt. The tooltip is always `statusLine`. A snapshot that cannot be read shows its error.
struct InstanceStatus: View {
  @EnvironmentObject var state: RackBridgeState

  var body: some View {
    let b = state.snapshot?.bridge
    let refused = state.snapshot?.studio.refused
    let decodeError = state.decodeError
    let color: Color = switch (decodeError != nil, b?.state) {
    case (true, _): .red
    case (false, .running): .green
    case (false, .error), (false, .lost): .red
    default: .gray
    }
    let text = decodeError.map { "Cannot read the plug-in: \($0)" }
      ?? b.map { StatusText.instanceLine($0, refused: refused) } ?? "Waiting for the plug-in…"
    HStack(alignment: .top, spacing: 6) {
      Circle().fill(color).frame(width: 8, height: 8).padding(.top, 5)
      Text(text)
        .font(.callout)
        .lineLimit(4)
        .truncationMode(.middle)
        .fixedSize(horizontal: false, vertical: true)
        .frame(maxWidth: .infinity, alignment: .leading)
        .textSelection(.enabled)
        .help(b.map { StatusText.statusLine($0, refused: refused) } ?? text)
    }
  }
}

/// Under the instance header on a page opened from a voice row (a voice's calibration page, the calibration tables):
/// Back to the role page and the page's title.
struct InstanceBackRow: View {
  @EnvironmentObject var state: RackBridgeState
  let place: Place

  var body: some View {
    HStack(spacing: 8) {
      if let back = place.back, let title = place.backTitle(label: "", width: ButtonTitle.width) {
        Button("‹ \(title)") { state.go(back) }
          .fixedSize()
          .accessibilityLabel("Back to the Voice page")
      }
      Text(place.title ?? "")
        .font(.headline)
        .lineLimit(1)
        .frame(maxWidth: .infinity, alignment: .leading)
    }
    .disabled(!state.editable)
    .padding(.horizontal, 12)
    .padding(.bottom, 8)
  }
}

/// The rack level's header (§2.2): Back (`‹ Back to "Lead"` on the overview, `‹ Rack` on a jack and on a page opened
/// from the overview), the place's title (a jack's label), the line that says the rack is shared, and the notices as on
/// the instance level. A snapshot that cannot be read shows its error in place of the notices (the rack has no status
/// line of its own).
struct RackHeader: View {
  @EnvironmentObject var state: RackBridgeState
  let place: Place

  var body: some View {
    VStack(alignment: .leading, spacing: 8) {
      let label = state.snapshot?.instance.label ?? ""
      HStack(spacing: 8) {
        if let back = place.back, let title = place.backTitle(label: label, width: ButtonTitle.width) {
          Button("‹ \(title)") { state.go(back) }
            .fixedSize()
            .accessibilityLabel(place.backTitle(label: label, width: { _ in 0 }) ?? title)   // the whole label for VoiceOver
            .help(back == .role ? "Back to this instance's page" : "Back to the rack")
        }
        Text(place.title(ports: state.snapshot?.studio.ports ?? []) ?? "Rack")
          .font(.headline)
          .lineLimit(1)
          .frame(maxWidth: .infinity, alignment: .leading)
      }
      .disabled(!state.editable)
      Text("Shared by every RackBridge in this Live set's process.")
        .font(.caption)
        .foregroundStyle(.secondary)
        .fixedSize(horizontal: false, vertical: true)
        .frame(maxWidth: .infinity, alignment: .leading)
      if let e = state.decodeError {
        Text("Cannot read the plug-in: \(e)")
          .font(.callout)
          .foregroundStyle(.red)
          .lineLimit(4)
          .truncationMode(.middle)
          .fixedSize(horizontal: false, vertical: true)
          .frame(maxWidth: .infinity, alignment: .leading)
          .textSelection(.enabled)
      }
      NoticeList(rack: true)   // phase E: the problem's reason in its notice (this header has no status line)
    }
    .padding(12)
  }
}

/// One line per notice; a notice that asks for a restart carries the button. At most `maxHeight` tall, so the page
/// below keeps its room down to the minimum editor size (420 x 320): rows past that are cut off (each row's tooltip
/// is its full text).
struct NoticeList: View {
  @EnvironmentObject var state: RackBridgeState
  static let maxHeight: CGFloat = 72
  /// Phase E: the rack header's list (`Notices.list(for:rack:)`).
  var rack = false

  var body: some View {
    let notices = state.decodeError == nil ? (state.snapshot.map { Notices.list(for: $0, rack: rack) } ?? []) : []
    if !notices.isEmpty {
      // Plain rows, no ScrollView and no ViewThatFits. In Live's plug-in windows (2026-11-04, render-order and
      // sample-rate notices at 520 x 420) a ViewThatFits laid the rows out at their one-line width (the header grew
      // past the view and was clipped on both sides), and inside a ScrollView the text was drawn about 6 % wider than
      // its laid-out frame, so it ran past the right edge (83fe2a8, c389c55). The same text outside the ScrollView
      // wrapped correctly in Live; offscreen, all three versions looked right.
      VStack(alignment: .leading, spacing: 4) {
        ForEach(notices) { NoticeRow(notice: $0) }
      }
      .frame(minWidth: 0, maxWidth: .infinity, maxHeight: Self.maxHeight, alignment: .topLeading)
      .fixedSize(horizontal: false, vertical: true)
      .frame(maxHeight: Self.maxHeight, alignment: .top)
      .clipped()
    }
  }
}

struct NoticeRow: View {
  @EnvironmentObject var state: RackBridgeState
  let notice: Notice

  var body: some View {
    // The text in a frame as wide as the row allows: the most flexible child, so the icon and the button are sized
    // first and the text wraps in what is left. With a Spacer instead, Live laid the text out at its one-line width
    // and pushed the button out of view (not offscreen).
    HStack(alignment: .firstTextBaseline, spacing: 6) {
      Image(systemName: icon).foregroundStyle(color)
      Text(notice.text)
        .font(.caption)
        .fixedSize(horizontal: false, vertical: true)
        .frame(maxWidth: .infinity, alignment: .leading)
        .help(notice.text)
      if notice.action == .restartAudio {
        Button("Restart audio") { state.send(.restart) }
          .controlSize(.small)
          .disabled(state.busy != nil)
          .fixedSize()
      }
    }
  }

  private var icon: String {
    switch notice.level {
    case .error: return "xmark.octagon.fill"
    case .warning: return "exclamationmark.triangle.fill"
    case .info: return "info.circle"
    }
  }

  private var color: Color {
    switch notice.level {
    case .error: return .red
    case .warning: return .orange
    case .info: return .secondary
    }
  }
}
