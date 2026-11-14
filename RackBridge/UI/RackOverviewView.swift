import SwiftUI

/// The rack's first page (instance-and-rack §2.2): the interfaces and the one Live plays on, then one card per module
/// (`RackOverview`, UI/Core) with its jacks as numbered round buttons in rows of eight and the In-use lines under them,
/// then the rows that open the other rack pages. A jack's button and its In-use line open the jack's page
/// (`Place.jack`). Plain rows: fixed-size buttons, text in frames that wrap (`fitsWidth`).
struct RackOverviewView: View {
  @EnvironmentObject var state: RackBridgeState

  var body: some View {
    let o = RackOverview(state.snapshot ?? Snapshot())
    Form {
      Section {
        if let r = o.recovery {
          // Phase E (design §2.2): while the rack does not play, what leads to the fix, at the top: the header's notice's
          // place (Start from a working setup also asks for the recovery draft when this editor holds none).
          VStack(alignment: .leading, spacing: 6) {
            Label(r.text, systemImage: r.level == .error ? "xmark.octagon.fill" : "exclamationmark.triangle.fill")
              .foregroundStyle(r.level == .error ? Color.red : Color.orange)
              .fitsWidth()
            Button(r.button) { if r.startsRecovery { state.startRecovery() } else { state.perform(r.action) } }
              .fixedSize()
          }
        }
        ForEach(Array(o.interfaces.enumerated()), id: \.offset) { _, line in Text(line).fitsWidth() }
        if let live = o.live { Text(live).foregroundStyle(.secondary).fitsWidth() }
        if let e = o.empty { Text(e).foregroundStyle(.secondary).fitsWidth() }
      }
      ForEach(o.cards) { card in
        Section {
          ModuleCardView(card: card)
        } header: {
          if let h = card.heading { Text(h) }
        }
      }
      if !o.cards.isEmpty {
        Section {
          JackLegend()
        } footer: {
          Text(HardwareInfo.portsLine).sectionFooter()   // where jacks and modules are changed (0.2.1's Ports page line)
        }
      }
      Section {
        ForEach(RackOverviewView.rows, id: \.place) { row in
          Button { state.go(row.place) } label: {
            HStack(spacing: 8) {
              VStack(alignment: .leading, spacing: 2) {
                Text(row.place.title ?? "")
                Text(row.line).font(.caption).foregroundStyle(.secondary).fixedSize(horizontal: false, vertical: true)
              }
              .frame(minWidth: 0, idealWidth: TextWidth.ideal, maxWidth: .infinity, alignment: .leading)
              Image(systemName: "chevron.right").foregroundStyle(.secondary)
            }
            .contentShape(Rectangle())
          }
          .buttonStyle(.plain)
          .accessibilityLabel(row.place.title ?? "")
          .accessibilityHint(row.line)
        }
      }
    }
    .formStyle(.grouped)
  }

  /// The rows under the cards (design §2.2): Edit setup, Audio and timing, Diagnostics.
  static let rows: [(place: Place, line: String)] = [
    (.setup(focus: nil), "The audio interface, its modules and the interface Live plays on."),
    (.audio(focus: nil), "Timing trims, buffers, the inputs and Restart audio."),
    (.diagnostics, "The bridge's status, counters and timing lines, for a problem report."),
  ]
}

/// One module: its title and connection line, its jack rows, the In-use lines and the free count.
struct ModuleCardView: View {
  @EnvironmentObject var state: RackBridgeState
  let card: RackOverview.Card

  var body: some View {
    VStack(alignment: .leading, spacing: 2) {
      Text(card.title).font(.headline).fitsWidth(lines: 1)
      if let line = card.line { Text(line).font(.caption).foregroundStyle(.secondary).fitsWidth() }
    }
    ForEach(card.rows) { JackRowView(row: $0) }
    if !card.inUse.isEmpty || card.free != nil {
      VStack(alignment: .leading, spacing: 2) {
        ForEach(card.inUse) { line in
          Button { state.go(.jack(port: line.port)) } label: {
            Text(line.text).font(.caption).multilineTextAlignment(.leading).fitsWidth()
              .contentShape(Rectangle())
          }
          .buttonStyle(.plain)
          .help("Open this jack")
        }
        if let free = card.free { Text(free).font(.caption).foregroundStyle(.secondary).fitsWidth() }
      }
    }
  }
}

/// One row of up to eight jack buttons, led by its kind ("out", "in", "gate"; blank on a kind's second row).
struct JackRowView: View {
  let row: RackOverview.JackRow
  static let leadWidth: CGFloat = 34

  var body: some View {
    HStack(spacing: JackButton.spacing) {
      Text(row.lead)
        .font(.caption)
        .foregroundStyle(.secondary)
        .frame(width: JackRowView.leadWidth, alignment: .leading)
        .accessibilityHidden(true)
      ForEach(row.jacks) { JackButton(jack: $0) }
    }
  }
}

/// A jack: a round button with its number, filled by what holds it (an output or gate) or whether a route reads it (an
/// input), grey when reserved, ringed when this instance holds it. Its accessibility label and tooltip say it all in
/// words. 26 pt across: eight in a row take 236 pt, so a row fits a 396 pt page beside its kind word.
struct JackButton: View {
  @EnvironmentObject var state: RackBridgeState
  let jack: RackOverview.Jack
  static let size: CGFloat = 26
  static let spacing: CGFloat = 4
  /// An input a route reads (teal: not the blue of a Voice output; the legend uses the same fill).
  static let readFill = Color.teal.opacity(0.4)

  var body: some View {
    Button { state.go(.jack(port: jack.port)) } label: {
      Text("\(jack.number)")
        .font(.caption.monospacedDigit())
        .foregroundStyle(jack.tint == .reserved ? Color.secondary : Color.primary)
        .frame(width: JackButton.size, height: JackButton.size)
        .background(Circle().fill(fill))
        .overlay(Circle().strokeBorder(jack.mine ? Color.primary : Color.secondary.opacity(0.5), lineWidth: jack.mine ? 2 : 1))
        .contentShape(Circle())
    }
    .buttonStyle(.plain)
    .fixedSize()
    .accessibilityLabel(jack.accessibility)
    .help(jack.accessibility)
  }

  private var fill: Color {
    if jack.kind == .input { return jack.tint == .reserved ? PortTable.Tint.reserved.color : jack.read ? JackButton.readFill : .clear }
    return jack.tint.color
  }
}

/// What the fills and the ring mean (colour is never the only carrier: the In-use lines say it in words).
struct JackLegend: View {
  var body: some View {
    let legend = PortTable.Tint.legend
    VStack(alignment: .leading, spacing: 4) {
      ForEach([Array(legend.prefix(3)), Array(legend.dropFirst(3))], id: \.self) { line in
        HStack(spacing: 12) {
          ForEach(line, id: \.self) { t in
            HStack(spacing: 4) {
              Circle().fill(t.color).frame(width: 12, height: 12)
              Text(t.title)
            }
          }
        }
      }
      HStack(spacing: 12) {
        HStack(spacing: 4) {
          Circle().strokeBorder(Color.primary, lineWidth: 2).frame(width: 12, height: 12)
          Text("This instance")
        }
        HStack(spacing: 4) {
          Circle().fill(JackButton.readFill).frame(width: 12, height: 12)
          Text("Input read by a route")
        }
      }
    }
    .font(.caption)
    .foregroundStyle(.secondary)
    .accessibilityElement(children: .combine)
  }
}

extension PortTable.Tint {
  /// System colours, which adapt to light and dark mode, kept faint so the number stays readable.
  var color: Color {
    switch self {
    case .none: return .clear
    case .voice: return Color.blue.opacity(0.35)
    case .clock: return Color.orange.opacity(0.4)
    case .cv: return Color.green.opacity(0.35)
    case .test: return Color.purple.opacity(0.4)
    case .reserved: return Color.gray.opacity(0.3)
    case .other: return Color.pink.opacity(0.4)   // not teal: that is an input a route reads (`JackButton.readFill`)
    }
  }
}
