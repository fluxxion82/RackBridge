import SwiftUI

/// M7 Task 18 (design §11.1), simplified in 0.2.1: the Hardware page. Setup (the draft's check, Revert, Apply); the audio
/// interface RackBridge plays on (status, Change…, its trim, buffer and removal; without one, the connected interfaces to
/// choose from); the interface Live plays on; the modules per interface (Add, Edit, Remove), the generic interface's form.
/// Every edit goes to the draft (`HardwarePage`); the plug-in checks it (`checkStudio`) and only a checked, valid draft
/// can be applied (`setStudio`). A refused config.json is shown as read, with the one recovery offer.
struct HardwareView: View {
  /// Test hook (the layout harness only): an animated scroll in a window that is never on screen may never advance, so
  /// the harness checks where a mark's jump lands without the animation. True otherwise.
  @MainActor static var animatesScroll = true
  @EnvironmentObject var state: RackBridgeState
  @Environment(\.accessibilityReduceMotion) private var reduceMotion

  var body: some View {
    let s = state.snapshot ?? Snapshot()
    let page = state.hardware
    let detected = HardwarePage.detected(s)
    ScrollViewReader { proxy in
    Form {
      if let refused = s.studio.refused { RefusedSection(refused: refused, readable: page.unreadable == nil) }
      if let raw = page.unreadable { UnreadableSection(raw: raw) }
      ApplySection(snapshot: s)
      if let id = page.draft.usbChannelsRepair(detected: detected) { RepairSection(snapshot: s, module: id) }
      InterfaceSection(snapshot: s, detected: detected)
      if let form = page.genericForm, form.newDevice != nil { GenericFormSection(snapshot: s, form: form) }
      LiveDeviceSection(snapshot: s, detected: detected)
      ForEach(page.draft.interfaceSection(detected: detected).groups, id: \.device) { group in
        if let device = page.draft.devices.first(where: { $0.id == group.device }) {
          ModulesSection(snapshot: s, device: device, title: group.title, detected: detected)
          if let form = page.genericForm, form.newDevice == nil, form.device == device.id {
            GenericFormSection(snapshot: s, form: form)
          }
        }
      }
      AdvancedSection(snapshot: s)
    }
    .formStyle(.grouped)
    // Review in Live: a "custom" mark opened Advanced; once its rows exist (they are the form's own rows, so the reader
    // finds their ids), take the request once, bring the row into view and flash it (Reduce Motion: just the scroll).
    .onChange(of: state.hardware.scrollTarget) { _, target in
      guard target != nil else { return }
      DispatchQueue.main.asyncAfter(deadline: .now() + 0.15) {
        var page = state.hardware
        guard let flash = page.takeScrollTarget() else { return }
        if reduceMotion { page.clearHighlight() }
        // Scroll first: a state change published in the same turn, before the scroll, cancelled it (seen offscreen).
        if reduceMotion || !HardwareView.animatesScroll { proxy.scrollTo(flash.id, anchor: .top) }
        else { withAnimation { proxy.scrollTo(flash.id, anchor: .top) } }
        state.setHardwareView { $0 = page }
        // Only this activation's flash ends (a later press on the same row keeps its own).
        DispatchQueue.main.asyncAfter(deadline: .now() + 1.2) {
          if reduceMotion { state.setHardwareView { $0.endHighlight(flash.token) } }
          else { withAnimation(.easeOut(duration: 0.4)) { state.setHardwareView { $0.endHighlight(flash.token) } } }
        }
      }
    }
    }
    // Hardware page 0.2.1: Advanced opens by itself once per appearance when a field is custom (`HardwarePage.appeared`).
    .onAppear { state.setHardwareView { $0.appeared(state.snapshot) } }
    .onDisappear { state.setHardwareView { $0.left() } }
  }
}

/// Hardware page 0.2.1, owner's review: the mark on a row with fields that are not their ordinary values, naming them
/// ("custom: timing trim, buffer"). A button (it takes the keyboard focus as any button does): it opens Advanced and
/// brings those fields into view. On a line of its own under the row's name, wrapping, so it never widens the row.
private struct CustomMark: View {
  @EnvironmentObject var state: RackBridgeState
  let fields: [String]
  let target: String

  var body: some View {
    Button { state.setHardwareView { $0.showInAdvanced(target) } } label: {
      Text(HardwarePage.Custom.label(fields))
        .font(.caption2)
        .multilineTextAlignment(.leading)
        .fixedSize(horizontal: false, vertical: true)
        .padding(.horizontal, 5)
        .padding(.vertical, 1)
        .overlay(Capsule().stroke(Color.secondary.opacity(0.6), lineWidth: 0.5))
    }
    .buttonStyle(.borderless)
    .foregroundStyle(.secondary)
    .help(HardwarePage.Custom.accessibility(fields))
    .accessibilityLabel(HardwarePage.Custom.accessibility(fields))
  }
}

/// A secondary caption line that wraps in its row.
private struct Caption: View {
  let text: String
  var color: Color = .secondary

  init(_ text: String, color: Color = .secondary) {
    self.text = text
    self.color = color
  }

  var body: some View {
    Text(text).font(.caption).foregroundStyle(color).fitsWidth()
  }
}

/// A section's title with its info button (Hardware page 0.2.1).
private struct InfoTitle: View {
  let title: String
  let info: String

  init(_ title: String, info: String) {
    self.title = title
    self.info = info
  }

  var body: some View {
    // Review in Live: the explanation opens inline under the title, pushing the section down (no popover over its row).
    VStack(alignment: .leading, spacing: 4) {
      HStack(spacing: 4) {
        Text(title)
        InfoButton(title)
      }
      InfoHelpText(key: title, text: info)
    }
  }
}

/// A button whose title wraps (a long label never widens the page).
private struct WrappingButton: View {
  let title: String
  let action: () -> Void

  init(_ title: String, action: @escaping () -> Void) {
    self.title = title
    self.action = action
  }

  var body: some View {
    Button(action: action) { Text(title).multilineTextAlignment(.leading).fitsWidth(ideal: 200) }
  }
}

/// config.json's studio was refused: shown as read, never saved over but by a valid Apply; the one recovery (v8, F4).
private struct RefusedSection: View {
  @EnvironmentObject var state: RackBridgeState
  let refused: String
  /// Gate F #7: the typed draft could take the file's studio (else "Setup as written" shows it).
  var readable = true

  var body: some View {
    Section {
      Caption(HardwareText.refused(refused), color: .red)   // the reason as the engine wrote it (labels inside)
      Caption(readable ? HardwareText.refusedReadable : HardwareText.refusedUnreadable)
      WrappingButton(HardwareText.recover) { state.recoverStudio() }
      Caption(HardwareText.recoverLine)
    } header: {
      Text(HardwareText.refusedTitle)
    }
  }
}

/// Gate F #7: the studio as config.json writes it, when the typed draft cannot take it (a key of the wrong type): shown
/// as written, with why, never passed off as an empty draft.
private struct UnreadableSection: View {
  let raw: HardwarePage.Unreadable

  var body: some View {
    Section {
      Caption(HardwareText.unreadable(raw.why), color: .orange)
      Text(raw.text).font(.caption.monospaced()).textSelection(.enabled).fitsWidth()
      Caption(HardwareText.unreadableHint)
    } header: {
      Text(HardwareText.unreadableTitle)
    }
  }
}

/// The draft's check, the instances that lose ports, Apply and Revert.
private struct ApplySection: View {
  @EnvironmentObject var state: RackBridgeState
  let snapshot: Snapshot

  var body: some View {
    let page = state.hardware
    let check = page.state(snapshot)
    let losses = check == .unchanged || check == .moved ? [] : page.draft.losses(ports: snapshot.studio.ports)
    Section {
      switch check {
      case .unchanged: Caption(HardwareText.inUse)
      case .pending: Caption("Checking the draft…")
      case .valid: Caption("The draft is valid.", color: .green)
      case .error(let e): Caption(StatusText.plain(e), color: .red)
      case .moved:   // T18-1: never applied over another instance's studio unasked
        Caption(HardwareText.moved,
                color: .orange)
        WrappingButton("Keep my edits") { state.rebaseHardware() }
      }
      if let e = snapshot.commandError, e.hasPrefix("setStudio:") { Caption(StatusText.plain(e), color: .red) }
      if !losses.isEmpty { Caption("Apply: \(HardwareDraft.lossLine(losses)).", color: .orange) }
      HStack(spacing: 8) {
        Button("Revert") { state.revertHardware() }
          .disabled(!page.changed(snapshot))
        Spacer(minLength: 4)
        Button("Apply") { state.applyHardware() }
          .disabled(!page.canApply(snapshot))
          .keyboardShortcut(.defaultAction)
      }
    } header: {
      Text(HardwareTitle.setup)
    }
  }
}

/// v9.12 (Step 2b): M6's map on a plain ES-8 over USB: the check's text and the one button that assigns exactly the
/// ES-8's USB channels.
private struct RepairSection: View {
  @EnvironmentObject var state: RackBridgeState
  let snapshot: Snapshot
  let module: String

  var body: some View {
    let check = state.hardware.state(snapshot)
    Section {
      if case .error(let e) = check { Caption(StatusText.plain(e), color: .red) } else if !snapshot.bridge.error.isEmpty { Caption(StatusText.plain(snapshot.bridge.error, refused: snapshot.studio.refused), color: .red) }
      WrappingButton("Use the ES-8's USB channels (outs 1–8, ins 1–4)") {
        state.editHardware { $0.applyUsbChannelsRepair(module) }
      }
    } header: {
      Text("ES-8 channels")
    }
  }
}

/// Hardware page 0.2.1: the Audio interface section. One row per interface record (ordinarily one); without one, the
/// connected interfaces to choose from, with the catalogue's suggestions and the generic form's entry (only then: with an
/// interface chosen, Change… lists the others); with several records, every row, and the line that this version plays
/// on one at a time.
private struct InterfaceSection: View {
  @EnvironmentObject var state: RackBridgeState
  let snapshot: Snapshot
  let detected: [DetectedDevice]

  var body: some View {
    let draft = state.hardware.draft
    let layout = draft.interfaceSection(detected: detected)
    Section {
      ForEach(layout.records, id: \.self) { id in
        if let d = draft.devices.first(where: { $0.id == id }) { DeviceRow(snapshot: snapshot, device: d, detected: detected) }
      }
      if let line = layout.severalLine { Caption(line, color: .orange) }
      if layout.records.isEmpty {
        Text(HardwareDraft.emptyInterfaceLine).fitsWidth()
        if layout.addRows.isEmpty { Caption("No audio interface is connected.", color: .orange) }
      }
      ForEach(layout.addRows, id: \.device.uid) { row in
        let d = row.device
        VStack(alignment: .leading, spacing: 4) {
          Text(row.title).fitsWidth()
          HStack(spacing: 8) {
            if let sug = row.suggestion {
              WrappingButton(sug.title) {
                state.editHardware { if let id = $0.addDevice(uid: d.uid, name: d.name) { $0.addBase(sug.type, device: id) } }
              }
            } else {
              Button("Add") { state.editHardware { $0.addDevice(uid: d.uid, name: d.name) } }
                .accessibilityLabel("Add \(d.name)")
            }
            if row.generic {
              WrappingButton("add an interface here") {
                let next = state.hardware.draft.freeDeviceId() ?? "dev?"
                state.setHardwareView { $0.openGeneric(device: next, newDevice: DraftDevice(id: next, uid: d.uid, name: d.name)) }
              }
            }
          }
        }
      }
    } header: {
      InfoTitle(HardwareTitle.audioInterface, info: HardwareInfo.audioInterface)
    }
  }
}

/// One interface record: its name, status, start error, notices, the replaced line, and Change… (Hardware page 0.2.1:
/// its trim, buffer and removal are in Advanced).
private struct DeviceRow: View {
  @EnvironmentObject var state: RackBridgeState
  @Environment(\.menusInert) private var inert
  let snapshot: Snapshot
  let device: DraftDevice
  let detected: [DetectedDevice]

  var body: some View {
    let page = state.hardware
    let status = HardwarePage.statusLine(device, snapshot)
    VStack(alignment: .leading, spacing: 4) {
      Text(device.name).fitsWidth()
      let fields = page.custom(snapshot).deviceFields(device.id)
      if !fields.isEmpty { CustomMark(fields: fields, target: HardwarePage.AdvancedTarget.device(device.id)) }
      Caption(status, color: status.hasPrefix("running") ? .secondary : status == HardwarePage.notConnected ? .orange : status == "stopped" ? .secondary : .red)
      if let e = HardwarePage.startError(device, snapshot) { Caption(e, color: .orange) }
      // T18-3: the bridge's notices for this device (a buffer size not applied on Live's own device, …).
      ForEach(HardwarePage.notices(device, snapshot), id: \.self) { Caption($0, color: .orange) }
      // T18-4: a replaced record starts without the trim and buffer size of the device it replaced.
      if page.replaced(device.id) { Caption("Replaced: its trim and buffer size start afresh (those were the previous device's).") }
      HStack(spacing: 8) {
        Menu {
          ForEach(detected.filter { $0.uid != device.uid }, id: \.uid) { d in
            Button(d.name) { state.editHardware { $0.replaceDevice(device.id, uid: d.uid, name: d.name) } }
          }
        } label: { Text(HardwareTitle.change) }
          .fixedSize()
          .allowsHitTesting(!inert)
          .help("Another connected interface takes this one's place; its modules stay on it. Live plays on stays where it was.")
          .accessibilityLabel("Change \(device.name)")
        Spacer(minLength: 0)
      }
    }
  }
}

/// Live plays on: a detected interface, or the empty record ("The same interface", left out of the JSON). Its output
/// channel is in Advanced.
private struct LiveDeviceSection: View {
  @EnvironmentObject var state: RackBridgeState
  @Environment(\.menusInert) private var inert
  let snapshot: Snapshot
  let detected: [DetectedDevice]

  var body: some View {
    let draft = state.hardware.draft
    let live = draft.liveDevice
    let empty = live.uid.isEmpty && live.name.isEmpty
    let found = empty || HardwareDraft.resolve(DraftDevice(id: "", uid: live.uid, name: live.name), in: detected) != nil
    let current = empty ? draft.liveDefaultLabel : live.name + (found ? "" : " (not connected)")
    Section {
      // Hardware page 0.2.1: always one line with the menu, never static text; its first entry "The same interface".
      HStack(spacing: 8) {
        Menu {
          Button { state.editHardware { $0.liveDevice = DraftLiveDevice() } } label: {
            MenuChoiceLabel(title: draft.liveDefaultLabel, marked: empty)
          }
          ForEach(detected, id: \.uid) { d in
            Button { state.editHardware { $0.liveDevice = DraftLiveDevice(uid: d.uid, name: d.name, channel: live.channel) } } label: {
              MenuChoiceLabel(title: d.name, marked: !empty && live.uid == d.uid)
            }
          }
        } label: { Text(current) }
          .fixedSize()
          .allowsHitTesting(!inert)
          .accessibilityLabel(HardwareTitle.livePlaysOn)
        Spacer(minLength: 0)
      }
      let fields = state.hardware.custom(snapshot).liveFields
      if !fields.isEmpty { CustomMark(fields: fields, target: HardwarePage.AdvancedTarget.live) }
    } header: {
      InfoTitle(HardwareTitle.livePlaysOn, info: HardwareInfo.livePlaysOn)
    }
  }
}

/// The modules on one interface, each hosted module right under its host (in the same column), with the Add menu.
private struct ModulesSection: View {
  @EnvironmentObject var state: RackBridgeState
  @Environment(\.menusInert) private var inert
  let snapshot: Snapshot
  let device: DraftDevice
  let title: String
  let detected: [DetectedDevice]

  var body: some View {
    let draft = state.hardware.draft
    let rows = draft.tree(device: device.id)
    let hosts = rows.map(\.module).filter { !draft.expanderChoices(host: $0.id).isEmpty }
    Section {
      ForEach(rows, id: \.module.id) { row in
        // Hardware page 0.2.1: no indentation; a hosted module follows its host and its line says where it sits.
        ModuleRow(snapshot: snapshot, module: row.module, detected: detected)
      }
      Menu {
        ForEach(draft.baseChoices(device: device.id), id: \.self) { t in
          Button(HardwareDraft.displayNames[t] ?? t) { state.editHardware { $0.addBase(t, device: device.id) } }
        }
        Button("Other interface (DC-coupled)…") { state.setHardwareView { $0.openGeneric(device: device.id) } }
        ForEach(hosts, id: \.id) { h in
          Section("On \(h.label)") {
            ForEach(draft.expanderChoices(host: h.id), id: \.self) { t in
              Button(HardwareDraft.displayNames[t] ?? t) { state.editHardware { $0.addExpander(t, host: h.id) } }
            }
          }
        }
      } label: { Text("Add a module") }
        .fixedSize()
        .allowsHitTesting(!inert)
      if rows.isEmpty { Caption("No module yet: add each module connected to this interface.") }
    } header: {
      // Hardware page 0.2.1: the interface is named once, in its own section; its name heads a group only with several.
      InfoTitle(title, info: HardwareInfo.modules)
    }
  }
}

/// One module: label, its line (what it gives, where it sits), the unverified line and the coupling note; Edit and Remove.
private struct ModuleRow: View {
  @EnvironmentObject var state: RackBridgeState
  let snapshot: Snapshot
  let module: DraftModule
  let detected: [DetectedDevice]

  var body: some View {
    let page = state.hardware
    let draft = page.draft
    let editing = page.editing == module.id
    VStack(alignment: .leading, spacing: 3) {
      HStack(spacing: 8) {
        Text(module.label).fitsWidth(ideal: 120)   // beside two buttons: the row asks for no more than the page gives
        Button(editing ? "Done" : "Edit") { state.setHardwareView { $0.editing = editing ? nil : module.id } }
          .accessibilityLabel("\(editing ? "Done editing" : "Edit") \(module.label)")   // T18-8: one label per module
        Button("Remove") { state.setHardwareView { $0.removing = module.id } }
          .accessibilityLabel("Remove \(module.label)")
      }
      Caption(HardwareDraft.moduleLine(module, in: draft))
      let fields = page.custom(snapshot).moduleFields(module.id)
      if !fields.isEmpty { CustomMark(fields: fields, target: HardwarePage.AdvancedTarget.module(module.id)) }
      if !HardwareDraft.verifiedTypes.contains(module.type) {
        Text(HardwareDraft.unverifiedLine).font(.caption2).foregroundStyle(.secondary).fitsWidth()
      }
      if let note = HardwareDraft.note(module) { Caption(note) }
      if page.removing == module.id { RemoveConfirm(snapshot: snapshot, module: module) }
      if editing { ModuleEditor(snapshot: snapshot, module: module, detected: detected) }
    }
  }
}

/// Removing a module lists what goes with it and the instances that lose ports first (design §11.1, F14).
private struct RemoveConfirm: View {
  @EnvironmentObject var state: RackBridgeState
  let snapshot: Snapshot
  let module: DraftModule

  var body: some View {
    let draft = state.hardware.draft
    let ids = draft.removal(module.id)
    let labels = ids.compactMap { id in draft.modules.first { $0.id == id }?.label }
    let losses = { () -> [String] in
      var d = draft
      d.remove(module.id)
      return d.losses(ports: snapshot.studio.ports)
    }()
    VStack(alignment: .leading, spacing: 4) {
      Caption("Removes \(labels.joined(separator: ", ")).", color: .orange)
      if !losses.isEmpty { Caption(HardwareDraft.lossLine(losses) + ".", color: .orange) }
      Caption(HardwareDraft.removalNote(module))
      HStack(spacing: 8) {
        Button("Remove") {
          state.editHardware { $0.remove(module.id) }
          state.setHardwareView { $0.removing = nil }
        }
        Button("Keep") { state.setHardwareView { $0.removing = nil } }
      }
    }
  }
}

/// A module's fields, only what a user decides (Hardware page 0.2.1): label; an ES-8's "Connected by" (one step: its
/// device and channels follow); an expander's header; the ESX-8CV's range; the ES-6's ES-7; a generic interface's form.
/// Channels and the ES-5's pair are in Advanced.
private struct ModuleEditor: View {
  @EnvironmentObject var state: RackBridgeState
  let snapshot: Snapshot
  let module: DraftModule
  let detected: [DetectedDevice]
  @State private var label = ""

  var body: some View {
    let draft = state.hardware.draft
    VStack(alignment: .leading, spacing: 6) {
      HStack(spacing: 8) {
        Text("Label").fixedSize()
        TextField("Label", text: $label).labelsHidden()
      }
      if let e = HardwareDraft.labelError(label) { Caption(e, color: .red) }
      if module.type == "es8" { LinkMenu(module: module, detected: detected) }
      if let header = module.header, let host = module.host {
        let free = (2...6).filter { h in h == header || !draft.modules.contains { $0.host == host && $0.header == h } }
        ChoiceMenu("Header", free.map { Choice(id: "\($0)", title: "header \($0)") }, selected: "\(header)") { id in
          state.editHardware { $0.setHeader(module.id, Int(id) ?? header) }
        }
      }
      if module.type == "esx8cv" {
        ChoiceMenu("Range", [Choice(id: "calibrated", title: "Calibrated (±5.33 V)"), Choice(id: "wide", title: "Wide (about ±9.3 V)")],
                   selected: module.range ?? "calibrated") { id in state.editHardware { $0.setRange(module.id, id) } }
      }
      if module.type == "es6" {
        Toggle("An ES-7 is fitted", isOn: Binding(get: { module.es7 == true }, set: { v in state.editHardware { $0.setEs7(module.id, v) } }))
      }
      if module.type == "generic", let device = module.device {
        WrappingButton("Edit the interface's jacks and volts…") { state.setHardwareView { $0.openGeneric(device: device, module: module.id) } }
      }
    }
    .padding(.vertical, 4)
    .onAppear { label = module.label }
    .onChange(of: label) { _, new in
      if new != module.label, HardwareDraft.labelError(new) == nil { state.editHardware { $0.setLabel(module.id, new) } }
    }
  }
}

/// Hardware page 0.2.1: the rare fields at the bottom, closed by default (`HardwarePage.advancedOpen`, view state). Its
/// first row opens and closes it; open, each block is a row of the form itself (`HardwarePage.advancedRows`) with the
/// id a "custom" mark scrolls to (review in Live: inside a DisclosureGroup's content those ids were never found, so the
/// jump did nothing). The row a jump lands on flashes (`HardwarePage.highlighted`).
private struct AdvancedSection: View {
  @EnvironmentObject var state: RackBridgeState
  let snapshot: Snapshot

  var body: some View {
    let page = state.hardware
    let draft = page.draft
    let open = page.advancedOpen
    Section {
      Button { state.setHardwareView { $0.advancedOpen.toggle() } } label: {
        HStack(spacing: 6) {
          Image(systemName: "chevron.right").rotationEffect(.degrees(open ? 90 : 0)).font(.caption).foregroundStyle(.secondary)
          Text("Timing trim, buffer, channels").fitsWidth()
          Spacer(minLength: 0)
        }
        .contentShape(Rectangle())
      }
      .buttonStyle(.plain)
      .accessibilityLabel("\(HardwareTitle.advanced): timing trim, buffer, channels")
      .accessibilityValue(open ? "expanded" : "collapsed")
      if open {
        ForEach(HardwarePage.advancedRows(draft), id: \.id) { row in
          AdvancedRowView(row: row, snapshot: snapshot)
            .listRowBackground(page.highlighted == row.id ? Color.accentColor.opacity(0.25) : nil)
            .id(row.id)
        }
      }
    } header: {
      InfoTitle(HardwareTitle.advanced, info: HardwareInfo.advanced)
    }
  }
}

/// One row of Advanced. Its content sits in an opaque container: a body that is a bare `switch` / `if` (or a
/// DisclosureGroup's content, as before) is flattened into the form's rows, which drops the `.id` given outside, and a
/// mark's `scrollTo` then found nothing (review in Live; confirmed offscreen).
private struct AdvancedRowView: View {
  @EnvironmentObject var state: RackBridgeState
  let row: HardwarePage.AdvancedRow
  let snapshot: Snapshot

  var body: some View {
    let draft = state.hardware.draft
    let named = draft.devices.count > 1
    VStack(alignment: .leading, spacing: 0) {
      switch row {
      case .interface(let id):
        if let d = draft.devices.first(where: { $0.id == id }) { InterfaceAdvanced(snapshot: snapshot, device: d, named: named) }
      case .live: LiveChannel()
      case .channelsHeading:
        VStack(alignment: .leading, spacing: 4) {
          HStack(spacing: 4) {
            Text("Module channels").font(.subheadline)
            InfoButton("Channels")
            Spacer(minLength: 0)
          }
          InfoHelpText(key: "Channels", text: HardwareInfo.channels)
        }
      case .module(let id):
        if let m = draft.modules.first(where: { $0.id == id }) { ModuleAdvanced(module: m) }
      case .removal(let id):
        if let d = draft.devices.first(where: { $0.id == id }) { InterfaceRemoval(snapshot: snapshot, device: d, named: named) }
      }
    }
    // Review in Live: every row leading-aligned like Timing trim and Buffer (a label row alone was centred).
    .frame(maxWidth: .infinity, alignment: .leading)
  }
}

/// One interface record's rare fields: the timing trim and the buffer size (its removal is at the bottom of Advanced).
private struct InterfaceAdvanced: View {
  @EnvironmentObject var state: RackBridgeState
  let snapshot: Snapshot
  let device: DraftDevice
  /// Several records: each block is headed by its interface's name.
  let named: Bool

  var body: some View {
    let page = state.hardware
    VStack(alignment: .leading, spacing: 6) {
      if named { Text(device.name).font(.subheadline).fitsWidth() }
      // 0.01 ms steps, typed or stepped; greyed with why while Live plays on this interface (the trim has no effect then).
      let inert = page.draft.livePlaysOn(device.id, detected: HardwarePage.detected(snapshot))
      let trim = page.deviceTrim(device.id, snapshot)
      HStack(spacing: 8) {
        Text("Timing trim").fixedSize()
        InfoButton("Timing trim", key: HardwarePage.helpKey("Timing trim", device: device.id))
        Spacer(minLength: 4)
        DeviceTrimField(device: device, snapshot: snapshot)
          .disabled(inert)
        Stepper("Timing trim", value: Binding(get: { trim }, set: { state.setDeviceTrim(device.id, ms: $0) }),
                in: -TrimMs.limit...TrimMs.limit, step: TrimMs.deviceStep)
          .labelsHidden()
          .accessibilityLabel("\(device.name) timing trim")
          .disabled(inert)
      }
      InfoHelpText(key: HardwarePage.helpKey("Timing trim", device: device.id), text: HardwareInfo.timingTrim)
      if inert { Caption(HardwareInfo.timingTrimNoEffect) }
      HStack(spacing: 8) {
        Text("Buffer").fixedSize()
        InfoButton("Buffer", key: HardwarePage.helpKey("Buffer", device: device.id))
        Spacer(minLength: 4)
        ChoiceMenu("\(device.name) buffer", HardwarePage.bufferChoices.map { Choice(id: $0.map(String.init) ?? "", title: $0.map { "\($0)" } ?? "Own") },
                   selected: page.bufferFrames(device.id, snapshot).map(String.init) ?? "") { id in
          state.setDeviceBuffer(device.id, frames: Int(id))
        }
      }
      InfoHelpText(key: HardwarePage.helpKey("Buffer", device: device.id), text: HardwareInfo.buffer)
    }
  }
}

/// Owner's review: Remove interface, at the bottom of Advanced (after the module channels), with its confirmation and
/// the instances that lose ports.
private struct InterfaceRemoval: View {
  @EnvironmentObject var state: RackBridgeState
  let snapshot: Snapshot
  let device: DraftDevice
  /// Several records: the interface is named.
  let named: Bool

  var body: some View {
    let page = state.hardware
    let removingKey = "device:\(device.id)"
    VStack(alignment: .leading, spacing: 6) {
      if named { Text(device.name).font(.subheadline).fitsWidth() }
      if page.removing == removingKey {
        let losses = { () -> [String] in
          var d = page.draft
          d.removeDevice(device.id)
          return d.losses(ports: snapshot.studio.ports)
        }()
        Caption("Removes \(device.name) and every module on it." + (losses.isEmpty ? "" : " \(HardwareDraft.lossLine(losses))."),
                color: losses.isEmpty ? .secondary : .orange)
        HStack(spacing: 8) {
          Button("Remove") {
            state.editHardware { $0.removeDevice(device.id) }
            state.setHardwareView { $0.removing = nil }
          }
          Button("Keep") { state.setHardwareView { $0.removing = nil } }
        }
      } else {
        Button("Remove interface") { state.setHardwareView { $0.removing = removingKey } }
          .accessibilityLabel("Remove \(device.name)")
      }
    }
  }
}

/// Review of 0.2.1, finding 1: the timing trim's text field. Its typed text is the page's (`HardwarePage.trimEntry`),
/// so a Revert, a completed Apply, another editor's studio or a replaced interface cancels it, and it is committed
/// only for the interface it was typed for: Return or the field losing the keyboard commits (a text that is not a
/// number is dropped), Escape drops it (the editor's key monitor hands Escape to a focused field of ours), Apply
/// commits it first, and a page change or the editor's close flushes it (`PendingDrafts`). A valid typed value counts
/// as a change at once (its check runs, Apply can follow). ↑ / ↓ step 0.01 ms from the typed value.
private struct DeviceTrimField: View {
  @EnvironmentObject var state: RackBridgeState
  let device: DraftDevice
  let snapshot: Snapshot
  @FocusState private var focused: Bool
  /// Its commit in `PendingDrafts` (a page change and the editor's close flush it); the page's guards make a flush after
  /// a reset or a replaced interface a no-op.
  @State private var flushToken: Int?

  var body: some View {
    let page = state.hardware
    let pending = page.trimEntry?.device == device.id
    TextField("\(device.name) timing trim", text: Binding(get: { state.hardware.trimText(device.id, snapshot) },
                                                         set: { v in state.typeDeviceTrim(device.id, v) }))
      .labelsHidden()
      .textFieldStyle(.roundedBorder)
      .monospacedDigit()
      .multilineTextAlignment(.trailing)
      .frame(width: 80)
      .overlay(RoundedRectangle(cornerRadius: 5).fill(Color.accentColor.opacity(pending ? 0.18 : 0)).allowsHitTesting(false))
      .focused($focused)
      .onSubmit { state.commitDeviceTrimText() }
      .onExitCommand { state.setHardwareView { $0.cancelTrim() } }
      .onChange(of: focused) { _, f in if !f { state.commitDeviceTrimText() } }
      .onKeyPress(.upArrow, phases: [.down, .repeat]) { press in step(press.modifiers.contains(.shift) ? 10 : 1) }
      .onKeyPress(.downArrow, phases: [.down, .repeat]) { press in step(press.modifiers.contains(.shift) ? -10 : -1) }
      .accessibilityLabel("\(device.name) timing trim")
      .accessibilityValue(StatusText.deviceTrim(page.deviceTrim(device.id, snapshot)))
      .onAppear {
        let st = state   // weak: the registration must not keep the state alive
        if flushToken == nil { flushToken = st.pendingDrafts.register { [weak st] in st?.commitDeviceTrimText() } }
      }
      .onDisappear {
        state.commitDeviceTrimText()
        if let t = flushToken { state.pendingDrafts.unregister(t) }
        flushToken = nil
      }
  }

  private func step(_ n: Int) -> KeyPress.Result {
    state.stepDeviceTrim(device.id, by: n)
    return .handled
  }
}

/// Live's output channel (Live's main output on the interface Live plays on); greyed for "The same interface".
private struct LiveChannel: View {
  @EnvironmentObject var state: RackBridgeState

  var body: some View {
    let live = state.hardware.draft.liveDevice
    let empty = live.uid.isEmpty && live.name.isEmpty
    HStack(spacing: 6) {
      Text("Live's output channel").fitsWidth(ideal: 150)
      Spacer(minLength: 4)
      Text("\(empty ? 1 : live.channel)").monospacedDigit().fixedSize()
      Stepper("Live's output channel", value: Binding(get: { live.channel },
                                                      set: { v in state.editHardware { $0.liveDevice.channel = min(max(v, 1), 64) } }),
              in: 1...64)
        .labelsHidden()
        .disabled(empty)
    }
    .help("The channel of Live's main output on the interface Live plays on.")
  }
}

/// One module's channels: First output / First input and Per-jack channels (a base module but a generic interface,
/// whose form holds them); an ES-5's pair.
private struct ModuleAdvanced: View {
  @EnvironmentObject var state: RackBridgeState
  let module: DraftModule

  var body: some View {
    VStack(alignment: .leading, spacing: 4) {
      Text(module.label).font(.subheadline).fitsWidth()
      if module.host == nil {
        if let outs = module.outs, !outs.isEmpty { FirstChannel(module: module, inputs: false, channels: outs) }
        if let ins = module.ins, !ins.isEmpty { FirstChannel(module: module, inputs: true, channels: ins) }
        PerJackChannels(module: module)
      }
      if module.type == "es5", module.pair != nil {
        HStack(spacing: 8) {
          Text("Pair").fixedSize()
          Spacer(minLength: 4)
          ChoiceMenu("\(module.label) pair", (1...4).map { Choice(id: "\($0)", title: "outs \(2 * $0 - 1)/\(2 * $0)") },
                     selected: "\(module.pair ?? 4)") { id in
            state.editHardware { $0.setPair(module.id, Int(id) ?? 4) }
          }
        }
      }
    }
  }
}

/// v9.12: the ES-8's link ("Connected by", Hardware page 0.2.1), in one step (`moveEs8`): USB, or ADAT behind a detected device that is not an Expert Sleepers
/// USB interface; the studio's device, outputs and inputs change together.
private struct LinkMenu: View {
  @EnvironmentObject var state: RackBridgeState
  @Environment(\.menusInert) private var inert
  let module: DraftModule
  let detected: [DetectedDevice]

  var body: some View {
    let choices = HardwareDraft.linkChoices(detected: detected)
    let device = state.hardware.draft.devices.first { $0.id == module.device }
    let current = module.link == "adat" ? "ADAT behind \(device?.name ?? "?")" : "USB"
    HStack(spacing: 8) {
      Text(HardwareTitle.connectedBy).fixedSize()
      Menu {
        ForEach(Array(choices.enumerated()), id: \.offset) { _, c in
          Button {
            state.editHardware { $0.moveEs8(link: c.link, uid: c.uid, name: c.name, id: module.id) }
          } label: {
            MenuChoiceLabel(title: c.title, marked: c.link == module.link && (c.link == "usb" || c.uid == device?.uid))
          }
        }
      } label: { Text(current) }
        .fixedSize()
        .allowsHitTesting(!inert)
    }
  }
}

/// "First output" / "First input": every jack shifts.
private struct FirstChannel: View {
  @EnvironmentObject var state: RackBridgeState
  let module: DraftModule
  let inputs: Bool
  let channels: [Int]

  var body: some View {
    let first = channels.first { $0 > 0 } ?? 1
    HStack(spacing: 6) {
      Text(inputs ? "First input" : "First output").fixedSize()
      Text("\(first)").monospacedDigit().fixedSize()
      Stepper(inputs ? "First input" : "First output",
              value: Binding(get: { first }, set: { v in state.editHardware { $0.setFirstChannel(module.id, inputs: inputs, first: v) } }),
              in: 1...256)
        .labelsHidden()
        .accessibilityLabel("\(module.label) \(inputs ? "first input" : "first output")")
    }
  }
}

/// Each jack's own channel (0 = not mapped), behind a disclosure.
private struct PerJackChannels: View {
  @EnvironmentObject var state: RackBridgeState
  let module: DraftModule
  @State private var open = false

  var body: some View {
    DisclosureGroup("Per-jack channels", isExpanded: $open) {
      VStack(alignment: .leading, spacing: 2) {
        ForEach(Array((module.outs ?? []).enumerated()), id: \.offset) { k, ch in jack(inputs: false, k: k, ch: ch) }
        ForEach(Array((module.ins ?? []).enumerated()), id: \.offset) { k, ch in jack(inputs: true, k: k, ch: ch) }
      }
    }
  }

  private func jack(inputs: Bool, k: Int, ch: Int) -> some View {
    HStack(spacing: 6) {
      Text("\(inputs ? "in" : "out") \(k + 1)").frame(width: 48, alignment: .leading)
      Text(ch == 0 ? "off" : "\(ch)").monospacedDigit().frame(width: 32, alignment: .trailing)
      Stepper("\(inputs ? "in" : "out") \(k + 1)",
              value: Binding(get: { ch }, set: { v in state.editHardware { $0.setChannel(module.id, inputs: inputs, jack: k + 1, channel: v) } }),
              in: 0...256)
        .labelsHidden()
        .accessibilityLabel("\(module.label) \(inputs ? "in" : "out") \(k + 1) channel")
    }
  }
}

/// Design §4.5: a generic interface (add or edit): label, outputs 0-32 and inputs 0-24 from their first channels, the
/// volts at full scale (no default), the DC flag; the hint and the cabling warning.
private struct GenericFormSection: View {
  @EnvironmentObject var state: RackBridgeState
  let snapshot: Snapshot
  let form: HardwarePage.GenericForm

  var body: some View {
    let draft = state.hardware.draft
    let deviceName = form.newDevice?.name ?? draft.devices.first { $0.id == form.device }?.name ?? form.device
    let set = { (f: @escaping (inout HardwarePage.GenericForm) -> Void) in
      state.setHardwareView { p in if p.genericForm != nil { f(&p.genericForm!) } }
    }
    let outFirst = form.outFirst ?? draft.nextFree(device: form.device, count: 1, inputs: false, except: form.module).first ?? 1
    let inFirst = form.inFirst ?? draft.nextFree(device: form.device, count: 1, inputs: true, except: form.module).first ?? 1
    Section {
      HStack(spacing: 8) {
        Text("Label").fixedSize()
        TextField("Label", text: Binding(get: { form.label }, set: { v in set { $0.label = v } })).labelsHidden()
      }
      if let e = HardwareDraft.labelError(form.label) { Caption(e, color: .red) }
      counter("Outputs", form.outs, 0...32) { v in set { $0.outs = v } }
      if form.outs > 0 { counter("First output", outFirst, 1...256) { v in set { $0.outFirst = v } } }
      counter("Inputs", form.ins, 0...24) { v in set { $0.ins = v } }
      if form.ins > 0 { counter("First input", inFirst, 1...256) { v in set { $0.inFirst = v } } }
      if form.outs > 0 { volts("Outputs' volts at full scale", form.outVolts) { v in set { $0.outVolts = v } } }
      if form.ins > 0 { volts("Inputs' volts at full scale", form.inVolts) { v in set { $0.inVolts = v } } }
      Caption("Not known? Enter 10, Apply, send +5 V (Rack › Output and input trim, Output trim, Test) and enter twice what your meter reads")
      if form.ins > 0 {
        Toggle("Inputs are DC-coupled", isOn: Binding(get: { form.inDc }, set: { v in set { $0.inDc = v } }))
        Caption("Most interfaces' inputs are AC-coupled: they cannot carry CV")
      }
      Caption(HardwareDraft.cablingWarning, color: .orange)
      HStack(spacing: 8) {
        Button("Cancel") { state.setHardwareView { $0.genericForm = nil } }
        Spacer(minLength: 4)
        Button(form.module == nil ? "Add" : "Done") { state.commitGenericForm() }
          .disabled(HardwareDraft.labelError(form.label) != nil || (form.outs == 0 && form.ins == 0))
      }
    } header: {
      Text(form.module == nil ? "Other interface on \(deviceName)" : "Interface on \(deviceName)")
    }
  }

  private func counter(_ title: String, _ value: Int, _ range: ClosedRange<Int>, _ set: @escaping (Int) -> Void) -> some View {
    HStack(spacing: 6) {
      Text(title).fixedSize()
      Text("\(value)").monospacedDigit().fixedSize()
      Stepper(title, value: Binding(get: { value }, set: set), in: range).labelsHidden()
    }
  }

  private func volts(_ title: String, _ text: String, _ set: @escaping (String) -> Void) -> some View {
    HStack(spacing: 8) {
      Text(title).fitsWidth(ideal: 150)
      TextField("V", text: Binding(get: { text }, set: set)).labelsHidden().frame(width: 60)
      Text("V").foregroundStyle(.secondary).fixedSize()
    }
  }
}
