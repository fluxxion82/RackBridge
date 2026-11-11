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

/// The bare port menu of one signal id (`Signal`), for rows that hold several (the Voice page): None, the ES-5
/// gates, the ES-8 outputs. Ports this instance may not claim are listed disabled with the reason (taken by another
/// instance, reserved, held by this instance for another signal); the ES-5 gates are left out while the ES-5 is
/// disabled, except a gate still chosen, and always for a signal that carries a level (`Signal.continuous`: pitch,
/// velocity, mod, CV need an ES-8 output).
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
    Menu(current) {
      Button { state.setPort(signal, nil) } label: { MenuChoiceLabel(title: "None", marked: chosen == nil) }
      // Schema 7: a gate row is the only kind a continuous signal cannot take (Task 17b groups the rows by module).
      let gates = Signal.continuous(signal) ? [] : rows.filter { $0.kind == "gate" }
      if !gates.isEmpty {
        Section("ES-5 gates") { items(gates, chosen: chosen) }
      }
      Section("ES-8 outputs") { items(rows.filter { $0.kind != "gate" }, chosen: chosen) }
    }
    .fixedSize()
    .accessibilityLabel(Signal.title(signal))
    .accessibilityValue(current)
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
