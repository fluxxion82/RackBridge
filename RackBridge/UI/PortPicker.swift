import AppKit
import SwiftUI

/// A port menu for one signal id (`Signal`) in a labelled row: see `PortMenu`.
struct PortPicker: View {
  let signal: String
  let snapshot: Snapshot
  var title: String { Signal.title(signal) }

  var body: some View {
    LabeledContent(title) { PortMenu(signal: signal, snapshot: snapshot) }
  }
}

/// The bare port menu of one signal id (`Signal`), for rows that hold several (the Voice page): None, then the
/// instance device's outputs in sections by module (Task 17b: `PortTable.grouped`), each level port with its range
/// ("ES-3 out 2 · ±10 V"), an ESX-8CV output in a gate picker marked "slow". Ports this instance may not claim are listed
/// disabled with the reason (taken by another instance, reserved, held by this instance for another signal); gates are
/// left out for a signal that carries a level (`Signal.continuous`: pitch, velocity, mod, CV, Aux need a level). A
/// current choice the device lacks is listed last, disabled, with the studio's reason.
///
/// The rows are `Button`s in a `Menu`, not the options of a menu-style `Picker`: SwiftUI drops `.disabled` on a
/// menu `Picker`'s options on macOS, so inside Live's plug-in window the reserved rows looked selectable. A `Menu`
/// button becomes a real NSMenu item, which stays disabled (greyed, no reaction to a click). The chosen row is
/// marked with a checkmark and stays enabled even when it is no longer claimable, so the current choice is shown.
struct PortMenu: View {
  @EnvironmentObject var state: RackBridgeState
  let signal: String
  let snapshot: Snapshot

  var body: some View {
    let chosen = snapshot.instance.port(for: signal)
    let rows = PortTable.pickerRows(
      PortTable.rows(ports: snapshot.studio.ports, thisInstance: snapshot.instanceId, device: snapshot.instanceDevice,
                     signal: signal),
      selected: chosen, unresolved: snapshot.studio.unresolved)
    let current = chosen.map { id in rows.first { $0.id == id }?.name ?? PortTable.displayName(id, in: snapshot.studio.ports) } ?? "None"
    Menu(PortMenu.shortened(current)) {
      Button { state.setPort(signal, nil) } label: { MenuChoiceLabel(title: "None", marked: chosen == nil) }
      ForEach(PortTable.grouped(rows), id: \.module) { g in
        Section(g.module) { items(g.rows, chosen: chosen) }
      }
    }
    .fixedSize()
    .accessibilityLabel(Signal.title(signal))
    .accessibilityValue(current)
  }

  /// T17b-1, T18-8: the closed menu's label no wider than `fitting` ("ES-5 gate 8": a Voice row holds two menus, so an
  /// ES-8 and ES-5 pair keep their labels and two long ones still fit 420 pt): a longer label (a generic interface's 24
  /// code points, an ESX-8CV's) loses its module's middle and keeps its jack; the items and VoiceOver keep the full label.
  static func shortened(_ label: String, fitting: String = "ES-5 gate 8") -> String {
    #if os(macOS)
    let font = NSFont.systemFont(ofSize: NSFont.systemFontSize)
    let width: (String) -> Double = { Double(($0 as NSString).size(withAttributes: [.font: font]).width) }
    return PortTable.fitLabel(label, maxWidth: width(fitting), width: width)
    #else
    return label
    #endif
  }

  private func items(_ rows: [PortRow], chosen: String?) -> some View {
    ForEach(rows) { row in
      Button { state.setPort(signal, row.id) } label: { MenuChoiceLabel(title: row.title, marked: row.id == chosen) }
        .disabled(!row.selectable && row.id != chosen)
    }
  }
}

/// A menu row's label: the title, with a checkmark when it is the current choice.
struct MenuChoiceLabel: View {
  let title: String
  let marked: Bool

  var body: some View {
    if marked {
      Label(title, systemImage: "checkmark")
    } else {
      Text(title)
    }
  }
}

/// The claim error of a signal, under its row; nothing when there is none.
struct PortErrorLine: View {
  let signal: String
  let snapshot: Snapshot

  var body: some View {
    if let error = snapshot.portErrors[signal] {
      Label(PortTable.errorLine(port: snapshot.instance.port(for: signal), reason: error, in: snapshot.studio.ports),
            systemImage: "exclamationmark.circle")
        .font(.caption)
        .foregroundStyle(.red)
        .fitsWidth()
    }
  }
}
