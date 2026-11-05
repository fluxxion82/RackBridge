import SwiftUI

/// Label (the field shows the effective label: the track name while it follows the track), role (live: sends
/// `setRole`; the page switch's first entry is the active role's page and carries its name), page switch, the
/// bridge's status pill and the notices that apply (`Notices.list`). A snapshot that cannot be read replaces the
/// status with the decode error, hides the (stale) notices and disables the editor until a readable one arrives.
struct HeaderView: View {
  @EnvironmentObject var state: RackBridgeState
  @Binding var page: EditorPage
  @FocusState private var labelFocused: Bool

  var body: some View {
    let role = state.snapshot?.instance.role ?? "clock"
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
        .help("What this instance sends: Live's clock, MIDI notes as pitch and gate CV, eight automatable CV outputs, or a mix of the ES-8 inputs onto chosen outputs. The other roles' settings are kept.")
      }
      .disabled(!state.editable)
      // M4 fixes (R21): the pill and the page picker on one row, one candidate row per pill line, longest first (the
      // full line on a wide editor, "Running · 512 frames" at the default size); when none fits, the picker first and
      // the pill under it (its longest line that fits; a bridge's error or stop reason wraps onto two lines there).
      ViewThatFits(in: .horizontal) {
        ForEach(rowLines, id: \.self) { line in
          HStack(spacing: 8) {
            StatusPill(lines: line.map { [$0] }).fixedSize()
            Spacer(minLength: 4)
            pagePicker(role: role)
          }
        }
        VStack(alignment: .leading, spacing: 6) {
          pagePicker(role: role)
          StatusPill()
        }
      }
      NoticeList()
    }
    .padding(12)
    .onChange(of: labelFocused) { _, focused in
      if !focused { state.commitLabel() }
    }
  }

  private func pagePicker(role: String) -> some View {
    Picker("Page", selection: $page) {
      ForEach(EditorPage.allCases) { Text($0.title(role: role)).tag($0) }
    }
    .pickerStyle(.segmented)
    .labelsHidden()
    .fixedSize()
    .layoutPriority(1)
  }

  /// The lines tried beside the picker, one row each (`StatusText.pillRowLines`); [nil] while waiting for the plug-in
  /// or showing a decode error: one row with the pill's own text.
  private var rowLines: [String?] {
    guard state.decodeError == nil, let b = state.snapshot?.bridge else { return [nil] }
    return StatusText.pillRowLines(b)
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

/// The bridge's state on one line (two when no candidate fits): green while running, red for an error or a lost
/// device, grey otherwise. `lines`: the candidates to show (nil: all of `StatusText.pillLines`); the tooltip is always
/// the full line.
struct StatusPill: View {
  @EnvironmentObject var state: RackBridgeState
  var lines: [String]? = nil

  var body: some View {
    let b = state.snapshot?.bridge
    let decodeError = state.decodeError
    let color: Color = switch (decodeError != nil, b?.state) {
    case (true, _): .red
    case (false, .running): .green
    case (false, .error), (false, .lost): .red
    default: .gray
    }
    HStack(spacing: 6) {
      Circle().fill(color).frame(width: 8, height: 8)
      Group {
        if let e = decodeError {
          Text("Cannot read the plug-in: \(e)")
            .lineLimit(2)
            .truncationMode(.middle)
            .fixedSize(horizontal: false, vertical: true)
        } else {
          // M4 fixes (R21): the longest line that fits on one line; when none does, the last wraps onto two lines (a
          // stopped, lost or failed bridge's only line is the full one, with its reason). The full line is the tooltip.
          let all = b.map(StatusText.pillLines) ?? ["Waiting for the plug-in…"]
          let candidates = lines ?? all
          ViewThatFits(in: .horizontal) {
            ForEach(candidates, id: \.self) { Text($0).lineLimit(1) }
            Text(candidates.last ?? "")
              .lineLimit(2)
              .truncationMode(.middle)
              .fixedSize(horizontal: false, vertical: true)
          }
          .help(all.first ?? "")
        }
      }
      .font(.callout)
      .textSelection(.enabled)
      // Never wider than offered, even if the text reports its one-line width (seen in Live's AU window: the
      // header grew past the view and was clipped on both sides); whatever does not fit is cut off.
      .frame(minWidth: 0, alignment: .leading)
      .clipped()
    }
    .padding(.horizontal, 8)
    .padding(.vertical, 4)
    .background(color.opacity(0.12), in: Capsule())
  }
}

/// One line per notice; a notice that asks for a restart carries the button. At most `maxHeight` tall: more
/// notices scroll, so the page below keeps its room down to the minimum editor size (420 x 320).
struct NoticeList: View {
  @EnvironmentObject var state: RackBridgeState
  static let maxHeight: CGFloat = 72
  /// The rows' laid-out height, measured inside the ScrollView (which sizes itself from it).
  @State private var rowsHeight: CGFloat = 0
  /// The width the header gives the list, measured outside the ScrollView; the rows get exactly this width.
  @State private var width: CGFloat = 0

  var body: some View {
    let notices = state.decodeError == nil ? (state.snapshot.map(Notices.list) ?? []) : []
    if !notices.isEmpty {
      // A vertical ScrollView, as tall as its rows up to maxHeight. The rows get a fixed frame of the measured width,
      // so their text wraps there whatever width the ScrollView proposes. In Live (2026-11-04, render-order and
      // sample-rate notices at 520 x 420) the rows were laid out at their one-line width, first under a ViewThatFits
      // (the header grew past the view and was clipped on both sides), then inside this ScrollView (83fe2a8: the
      // header fit, the text ran past the right edge and the Restart audio button was out of view). Neither was
      // reproduced in an offscreen NSHostingView.
      ScrollView(.vertical) {
        rows(notices)
          .frame(width: width > 0 ? width : nil, alignment: .leading)
          .onGeometryChange(for: CGFloat.self) { $0.size.height } action: { rowsHeight = $0 }
      }
      .scrollBounceBehavior(.basedOnSize)
      .frame(height: min(max(rowsHeight, 1), Self.maxHeight))
      // Never wider than offered (as the status pill).
      .frame(minWidth: 0, maxWidth: .infinity, alignment: .leading)
      .onGeometryChange(for: CGFloat.self) { $0.size.width } action: { width = $0 }
      .clipped()
    }
  }

  private func rows(_ notices: [Notice]) -> some View {
    VStack(alignment: .leading, spacing: 4) {
      ForEach(notices) { NoticeRow(notice: $0) }
    }
    .frame(maxWidth: .infinity, alignment: .leading)
  }
}

struct NoticeRow: View {
  @EnvironmentObject var state: RackBridgeState
  let notice: Notice

  var body: some View {
    HStack(alignment: .firstTextBaseline, spacing: 6) {
      Image(systemName: icon).foregroundStyle(color)
      Text(notice.text)
        .font(.caption)
        .fixedSize(horizontal: false, vertical: true)
        .textSelection(.enabled)
      if notice.action == .restartAudio {
        Spacer(minLength: 4)
        Button("Restart audio") { state.send(.restart) }
          .controlSize(.small)
          .disabled(state.busy != nil)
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
