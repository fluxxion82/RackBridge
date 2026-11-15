import SwiftUI

/// M7 Task 18 (design §11.1), simplified in 0.2.1; instance-and-rack phase D: Rack › Edit setup. The audio interface
/// RackBridge plays on (status, Change…; without one, the connected interfaces to choose from); the interface Live plays
/// on; the modules per interface (Add, Edit, Remove), the generic interface's form; Advanced. Every edit goes to the
/// draft (`HardwarePage`, one for the whole rack); the plug-in checks it (`checkStudio`) and only a checked, valid draft
/// can be applied (`setStudio`), from the Rack bar (`RackBarView`, which replaced the page's Setup section). A refused
/// config.json is shown as read, with the one recovery offer.
struct HardwareView: View {
  /// Test hook (the layout harness only): an animated scroll in a window that is never on screen may never advance, so
  /// the harness checks where a mark's jump lands without the animation. True otherwise.
  @MainActor static var animatesScroll = true
  @EnvironmentObject var state: RackBridgeState
  @Environment(\.accessibilityReduceMotion) private var reduceMotion
  /// Phase D: the row the place names (`Place.setup(focus:)`): brought into view and flashed once the page appears.
  var focus: SetupFocus? = nil

  var body: some View {
    let s = state.snapshot ?? Snapshot()
    let page = state.hardware
    let detected = HardwarePage.detected(s)
    ScrollViewReader { proxy in
    Form {
      if let refused = s.studio.refused { RefusedSection(refused: refused, readable: page.unreadable == nil) }
      if let raw = page.unreadable { UnreadableSection(raw: raw) }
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
    .modifier(JumpRequests(proxy: proxy))   // a "custom" mark's jump; phase E: a Show pressed on this page
    .onAppear { if let f = focus { RowJump.focus(state, proxy, row: f.row, reduceMotion: reduceMotion) } }
    }
    // Hardware page 0.2.1: Advanced opens by itself once per appearance when a field is custom (`HardwarePage.appeared`).
    .onAppear { state.setHardwareView { $0.appeared(state.snapshot) } }
    .onDisappear { state.setHardwareView { $0.left() } }
  }
}

/// The rack pages' jump (Hardware page 0.2.1's custom mark; phase D: a place's focus on Edit setup and on Audio and
/// timing): bring the row into view, then flash it through `HardwarePage`'s highlight for 1.2 s (Reduce Motion: the
/// scroll only). One jump at a time per editor: only one rack page shows. Which jump is the editor's latest, and for which
/// page, is the editor's own (`RackBridgeState.beginJump`, `isCurrent`: phase E), never shared between instances.
enum RowJump {
  /// Where the row lands: a little below the top edge (the row's own point at 30 % of its height meets the window's at
  /// 30 % of its height), so the section title above it stays in view; `.top` hid it.
  static let anchor = UnitPoint(x: 0.5, y: 0.3)

  /// Scroll first: a state change published in the same turn, before the scroll, cancelled it (seen offscreen). Only
  /// this activation's flash ends (a later press on the same row keeps its own).
  @MainActor static func land(_ state: RackBridgeState, _ proxy: ScrollViewProxy, page: HardwarePage,
                              flash: HardwarePage.Highlight, reduceMotion: Bool) {
    var page = page
    if reduceMotion { page.clearHighlight() }
    if reduceMotion || !HardwareView.animatesScroll { proxy.scrollTo(flash.id, anchor: RowJump.anchor) }
    else { withAnimation { proxy.scrollTo(flash.id, anchor: RowJump.anchor) } }
    state.setHardwareView { $0 = page }
    DispatchQueue.main.asyncAfter(deadline: .now() + 1.2) {
      if reduceMotion { state.setHardwareView { $0.endHighlight(flash.token) } }
      else { withAnimation(.easeOut(duration: 0.4)) { state.setHardwareView { $0.endHighlight(flash.token) } } }
    }
  }

  /// A place's focus: the same jump once the page's rows exist (0.15 s, as for a mark), without a request.
  /// The jump runs only if it is still this editor's latest one and its page is still shown (a navigation or a new focus
  /// within the 0.15 s delay leaves the old callback nothing to update: `RackBridgeState.isCurrent`).
  @MainActor static func focus(_ state: RackBridgeState, _ proxy: ScrollViewProxy, row: String, reduceMotion: Bool) {
    let ticket = state.beginJump()
    DispatchQueue.main.asyncAfter(deadline: .now() + 0.15) {
      guard state.isCurrent(ticket) else { return }
      var page = state.hardware
      let flash = page.flash(row)
      land(state, proxy, page: page, flash: flash, reduceMotion: reduceMotion)
    }
  }
}

/// A jump asked for on the page shown (`HardwarePage.scrollTarget`): a "custom" mark's on Edit setup (review in Live: it
/// opened Advanced); phase E, a notice's Show pressed on the page it points to (Edit setup, Audio and timing). Once the
/// rows exist (they are the form's own rows, so the reader finds their ids), the request is taken once and the row
/// brought into view and flashed (Reduce Motion: just the scroll). Like a place's focus (`RowJump.focus`), the request
/// belongs to the page and the activation that saw it (review round 1 of phase E and its confirmation): when the editor
/// left the page within the delay, the request was dropped with the page (`RackBridgeState`, at the change of place) and
/// the old page's callback does nothing, even when the editor came back to the same place; when a newer jump of this
/// editor started, that one owns it. Another editor's jumps never touch it.
struct JumpRequests: ViewModifier {
  @EnvironmentObject var state: RackBridgeState
  @Environment(\.accessibilityReduceMotion) private var reduceMotion
  let proxy: ScrollViewProxy

  func body(content: Content) -> some View {
    content.onChange(of: state.hardware.scrollTarget) { _, target in
      guard target != nil else { return }
      let ticket = state.beginJump()
      DispatchQueue.main.asyncAfter(deadline: .now() + 0.15) {
        guard state.isCurrent(ticket) else { return }
        var page = state.hardware
        guard let flash = page.takeScrollTarget() else { return }
        RowJump.land(state, proxy, page: page, flash: flash, reduceMotion: reduceMotion)
      }
    }
  }
}

/// A row a jump lands on: its id (a row of the form itself, so `scrollTo` finds it) and the flash while the highlight
/// names it, drawn behind the row's content (review round 1 of phase D: a `listRowBackground` flash was never drawn in
/// the harness's windows, so nothing could show that the row landed in view; the row's content fills its width).
struct JumpTarget: ViewModifier {
  @EnvironmentObject var state: RackBridgeState
  let id: String

  func body(content: Content) -> some View {
    content
      .background {
        if state.hardware.highlighted == id {
          // Decorative: it never takes a click meant for the row's controls (Codex, plan confirmation).
          RoundedRectangle(cornerRadius: 6).fill(Color.accentColor.opacity(0.25)).padding(-5).allowsHitTesting(false)
        }
      }
      .id(id)
      .onScrollVisibilityChange(threshold: 0.5) { state.rowVisibility(id, $0) }
      .onDisappear { state.rowVisibility(id, false) }
  }
}

/// Hardware page 0.2.1, owner's review: the mark on a row with fields that are not their ordinary values, naming them
/// ("custom: timing trim, buffer"). A button (it takes the keyboard focus as any button does): it opens Advanced and
/// brings those fields into view, or (phase D) an interface's opens Audio and timing at its trim and buffer. On a line
/// of its own under the row's name, wrapping, so it never widens the row.
private struct CustomMark: View {
  let fields: [String]
  let accessibility: String
  let action: () -> Void

  var body: some View {
    Button(action: action) {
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
    .help(accessibility)
    .accessibilityLabel(accessibility)
  }
}

/// A secondary caption line that wraps in its row (Edit setup and Audio and timing).
struct Caption: View {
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
        .modifier(JumpTarget(id: SetupFocus.refused.row))   // phase E: the refused notice's Show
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
    let steps = SetupSteps.lines(snapshot, draft: draft)
    Section {
      if !steps.isEmpty {
        // Phase E (design §2.4): while the interface is not connected, the three numbered lines over the section's rows;
        // the Audio interface focus (the offline notice's Show) lands here, the interface's row and its Change… below.
        VStack(alignment: .leading, spacing: 4) {
          ForEach(steps, id: \.self) { Text($0).fitsWidth() }
        }
        .frame(maxWidth: .infinity, alignment: .leading)
        .modifier(JumpTarget(id: SetupFocus.audioInterface.row))
      }
      ForEach(Array(layout.records.enumerated()), id: \.element) { k, id in
        if let d = draft.devices.first(where: { $0.id == id }) {
          // Phase D: the first record is the Audio interface focus, unless the numbered lines stand over it (phase E).
          DeviceRow(snapshot: snapshot, device: d, detected: detected)
            .modifier(JumpTarget(id: k == 0 && steps.isEmpty ? SetupFocus.audioInterface.row : "\(SetupFocus.audioInterface.row).\(id)"))
        }
      }
      if let line = layout.severalLine { Caption(line, color: .orange) }
      if layout.records.isEmpty {
        Text(HardwareDraft.emptyInterfaceLine).fitsWidth()
        // Phase G: the dead end, stated: no interface connected, nothing can be added.
        if layout.addRows.isEmpty { Caption(HardwareText.noneConnected, color: .orange) } else { Caption(HardwareText.detectedDevicesLine) }
      }
      ForEach(layout.addRows, id: \.device.uid) { row in
        let d = row.device
        VStack(alignment: .leading, spacing: 4) {
          Text(row.title).fitsWidth()
          // Phase G: the row's buttons one under the other (side by side the two texts asked for more than 396 pt).
          VStack(alignment: .leading, spacing: 4) {
            if let sug = row.suggestion {
              // Phase G: the interface and its module, whose Edit form opens with what it assumed.
              Button(sug.title) {
                state.addHardware { draft in draft.addDevice(uid: d.uid, name: d.name).map { draft.addBase(sug.type, device: $0) } }
              }
              .fixedSize()
            } else {
              Button(HardwareText.addAsInterface) { state.editHardware { $0.addDevice(uid: d.uid, name: d.name) } }
                .fixedSize()
                .accessibilityLabel("Add \(d.name) as the interface")
            }
            if row.generic {
              WrappingButton(HardwareText.addOwnJacks) {
                let next = state.hardware.draft.freeDeviceId() ?? "dev?"
                state.setHardwareView { $0.openGeneric(device: next, newDevice: DraftDevice(id: next, uid: d.uid, name: d.name)) }
              }
              Caption(HardwareText.ownJacksLine)
            }
          }
        }
      }
    } header: {
      InfoTitle(HardwareTitle.audioInterface, info: HardwareInfo.audioInterface)
    }
  }
}

/// One interface record: its name, status, start error, notices, the replaced line, Change… and (Phase G) Remove
/// interface with its confirmation (its trim and buffer are on Audio and timing, phase D).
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
      if !fields.isEmpty {
        CustomMark(fields: fields, accessibility: HardwarePage.Custom.audioAccessibility(fields)) {
          state.go(.audio(focus: .interface(device.id)))
        }
      }
      // Phase G: "connected · not applied yet" (an interface just added) is information, not an error.
      Caption(status, color: status.hasPrefix("running") || status.hasPrefix("connected") ? .secondary
                : status == HardwarePage.notConnected ? .orange : status == "stopped" ? .secondary : .red)
      if let e = HardwarePage.startError(device, snapshot) { Caption(e, color: .orange) }
      // T18-3: the bridge's notices for this device (a buffer size not applied on Live's own device, …).
      ForEach(HardwarePage.notices(device, snapshot), id: \.self) { Caption($0, color: .orange) }
      // T18-4: a replaced record starts without the trim and buffer size of the device it replaced.
      if page.replaced(device.id) { Caption("Replaced: its trim and buffer size start afresh (those were the previous device's).") }
      // Phase G: Change… chose an interface that cannot hold the modules as mapped: one sentence here, two ways on.
      if let misfit = page.misfit(device.id, detected: detected) {
        Caption(misfit, color: .orange)
        if page.removing == StartEmpty.key(device.id) {
          StartEmpty(snapshot: snapshot, device: device)
        } else {
          HStack(spacing: 8) {
            Button(HardwareText.keepModules) { state.setHardwareView { $0.keepModules(device.id) } }.fixedSize()
            Button(HardwareText.startEmpty) { state.setHardwareView { $0.removing = StartEmpty.key(device.id) } }.fixedSize()
          }
        }
      }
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
        if page.removing != InterfaceRemoval.key(device.id) {
          Button(HardwareText.removeInterface) { state.setHardwareView { $0.removing = InterfaceRemoval.key(device.id) } }
            .fixedSize()
            .accessibilityLabel("Remove \(device.name)")
        }
        Spacer(minLength: 0)
      }
      if page.removing == InterfaceRemoval.key(device.id) { InterfaceRemoval(snapshot: snapshot, device: device) }
    }
    .frame(maxWidth: .infinity, alignment: .leading)   // phase D: a focus's flash spans the row
  }
}

/// Phase G: "Start this interface empty"'s confirmation, under the interface's row: the modules that go and the instances
/// that lose ports (as a module's Remove lists them), then Remove or Keep.
private struct StartEmpty: View {
  @EnvironmentObject var state: RackBridgeState
  let snapshot: Snapshot
  let device: DraftDevice

  /// The page's `removing` value while this interface's emptying awaits its confirmation.
  static func key(_ device: String) -> String { "empty:\(device)" }

  var body: some View {
    let page = state.hardware
    let labels = page.draft.tree(device: device.id).map(\.module.label)
    let losses = page.emptyLosses(device.id, snapshot)
    VStack(alignment: .leading, spacing: 4) {
      Caption("Removes \(labels.joined(separator: ", ")) from \(device.name)." + (losses.isEmpty ? "" : " \(HardwareDraft.lossLine(losses))."),
              color: .orange)
        .fixedSize(horizontal: false, vertical: true)   // Gate G: in the row it was cut to one line at 420 pt (the losses lost)
      HStack(spacing: 8) {
        Button(HardwareText.removeModules) {
          state.editHardware { $0.emptyDevice(device.id) }
          state.setHardwareView { $0.removing = nil }
        }
        .fixedSize()
        Button("Keep") { state.setHardwareView { $0.removing = nil } }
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
      .modifier(JumpTarget(id: SetupFocus.livePlaysOn.row))   // phase D: the sample-rate notice's Show (phase E)
      let fields = state.hardware.custom(snapshot).liveFields
      if !fields.isEmpty {
        CustomMark(fields: fields, accessibility: HardwarePage.Custom.accessibility(fields)) {
          state.setHardwareView { $0.showInAdvanced(HardwarePage.AdvancedTarget.live) }
        }
      }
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
    Section {
      ForEach(rows, id: \.module.id) { row in
        // Hardware page 0.2.1: no indentation; a hosted module follows its host and its line says where it sits.
        ModuleRow(snapshot: snapshot, module: row.module, detected: detected)
      }
      Menu {
        // Phase H: one flat list of every module; an entry this setup has nowhere to connect is greyed, its help says why.
        // A module added opens in its Edit form, Connected to first (Phase G: what it assumed, to change).
        ForEach(draft.addChoices(device: device.id), id: \.type) { c in
          Button(c.title) {
            if c.type == "generic" { state.setHardwareView { $0.openGeneric(device: device.id) } }
            else { state.addHardware { $0.addFromMenu(c.type, device: device.id, detected: detected) } }   // Task 5: named banks
          }
          .disabled(c.why != nil)
          .help(c.why ?? "")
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
      if !fields.isEmpty {
        // Phase G: a module's channels and pair are in its Edit form; the mark opens it.
        CustomMark(fields: fields, accessibility: HardwarePage.Custom.editAccessibility(fields, module: module.label)) {
          state.setHardwareView { $0.showModule(module.id) }
        }
      }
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
    let losses = { () -> [String] in
      var d = draft
      d.remove(module.id)
      return d.losses(ports: snapshot.studio.ports)
    }()
    VStack(alignment: .leading, spacing: 4) {
      Caption(draft.removalLine(module.id), color: .orange)
      if let move = HardwareDraft.removalMoveLine(draft.keepableOnRemoval(module.id)) { Caption(move) }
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

/// A module's fields (Hardware page 0.2.1). Phase H: Connected to first (what is physically possible for its type in
/// this setup; changing it re-defaults what depends on it), then those fields (an expander's header, a base module's first
/// output and input with each jack's channel, an ES-5's pair or data channels), the sentence of what it uses with the
/// lines saying where that is a guess, the check's error when it names this module; then its label, the ESX-8CV's range,
/// the ES-6's ES-7, a generic interface's form.
private struct ModuleEditor: View {
  @EnvironmentObject var state: RackBridgeState
  let snapshot: Snapshot
  let module: DraftModule
  let detected: [DetectedDevice]
  @State private var label = ""

  var body: some View {
    let draft = state.hardware.draft
    VStack(alignment: .leading, spacing: 6) {
      ConnectedToMenu(module: module, detected: detected)
      // Addition A: a choice refused whole (an ES-6's lightpipe would have nowhere to go), the reason under the field (a
      // line of the form, so it wraps: inside the menu's stack it was cut to one line).
      if let r = state.hardware.refusedConnection, r.module == module.id { Caption(r.text, color: .red) }
      // Review h4: a connection its interface (one known device) cannot have, kept across Change…: fix it or remove.
      let impossible = draft.impossibleWiring(module.id)
      if let w = impossible { Caption(w, color: .red) }
      if module.type == "es6" { LightpipeMenu(module: module, detected: detected) }
      // Phase H: an interface's own ADAT port is an assumption; a wiring the migration chose asks to be confirmed.
      ForEach(HardwareText.connectionCaptions(for: module, in: draft), id: \.self) { Caption($0, color: $0 == HardwareText.wiringToConfirm ? .orange : .secondary) }
      if module.wiringToConfirm == true {
        Button(HardwareText.wiredSo) { state.editHardware { $0.confirmWiring(module.id) } }.fixedSize()
      }
      if let header = module.header, let host = module.host {
        let free = (2...6).filter { h in h == header || !draft.modules.contains { $0.host == host && $0.header == h } }
        ChoiceMenu("Header", free.map { Choice(id: "\($0)", title: "header \($0)") }, selected: "\(header)") { id in
          state.editHardware { $0.setHeader(module.id, Int(id) ?? header) }
        }
      }
      ModuleChannels(module: module)
      Caption(HardwareDraft.placement(module, in: draft))
      ForEach(HardwareText.formCaptions(for: module, in: draft, detected: detected), id: \.self) { Caption($0) }
      if draft.guessed.contains(module.id), module.onDevice {
        // Phase H: the guessed channels are right as they are (the check line goes, as after an edit).
        Button(HardwareText.channelsChecked) { state.editHardware { $0.guessed.remove(module.id) } }.fixedSize()
      }
      if let e = state.hardware.fieldError(module, snapshot), e != impossible.map({ StatusText.plain($0) }) { Caption(e, color: .red) }
      HStack(spacing: 8) {
        Text("Label").fixedSize()
        TextField("Label", text: $label).labelsHidden()
      }
      if let e = HardwareDraft.labelError(label) { Caption(e, color: .red) }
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

/// Phase H: a module's Connected to, one menu of what this setup offers for its type (`HardwareDraft.connectionChoices`:
/// USB or an interface's ADAT out for an ES-8, an ADAT out for an ES-3, a header for an ES-5, ES-6 or ESX, its own jacks
/// for a generic interface); a choice re-defaults what depends on it (`connect`). It replaced the ES-8's "Connected by"
/// and the hosted modules' "On".
/// Phase H: an ES-6's second wiring field: where its lightpipe goes (an ES-8's ADAT input, or an ADAT input of its
/// interface), its inputs set again at that bank's positions (`setLightpipe`).
private struct LightpipeMenu: View {
  @EnvironmentObject var state: RackBridgeState
  let module: DraftModule
  let detected: [DetectedDevice]

  var body: some View {
    let draft = state.hardware.draft
    VStack(alignment: .leading, spacing: 4) {
      Text(HardwareTitle.lightpipeTo).fixedSize()
      ChoiceMenu("\(module.label) lightpipe to", draft.lightpipeChoices(module.id).map { Choice(id: $0.id, title: $0.title) },
                 selected: draft.lightpipe(module.id)?.id ?? "") { id in
        state.editHardware { $0.setLightpipeFromMenu(module.id, id, detected: detected) }
      }
    }
  }
}

private struct ConnectedToMenu: View {
  @EnvironmentObject var state: RackBridgeState
  let module: DraftModule
  let detected: [DetectedDevice]

  var body: some View {
    // The menu under its title: side by side, a long host label ("header of ES-5 Eurorack Case Row") asked for more than
    // 396 pt (the harness's ideal-width check).
    VStack(alignment: .leading, spacing: 4) {
      Text(HardwareTitle.connectedTo).fixedSize()
      menu
    }
  }

  private var menu: some View {
    let draft = state.hardware.draft
    return ChoiceMenu("\(module.label) connected to",
                      draft.connectionChoices(module.id, detected: detected).map { Choice(id: $0.id, title: $0.title) },
                      selected: draft.connection(module.id)?.id ?? "") { id in
      let why = draft.connectRefusal(module.id, to: id, detected: detected)
      state.setHardwareView { $0.refusedConnection = why.map { HardwarePage.RefusedConnection(module: module.id, text: $0) } }
      if why == nil { state.editHardware { $0.connectFromMenu(module.id, to: id, detected: detected) } }
    }
  }
}

/// Hardware page 0.2.1: the rare field at the bottom, closed by default (`HardwarePage.advancedOpen`, view state). Its
/// first row opens and closes it; open, Live's output channel is a row of the form itself with the id a "custom" mark
/// scrolls to (review in Live: inside a DisclosureGroup's content ids were never found, so the jump did nothing), and
/// its one line says what it is for. Phase G: a module's channels and pair are in its Edit form, Remove interface on the
/// interface's row. The row a jump lands on flashes (`HardwarePage.highlighted`).
private struct AdvancedSection: View {
  @EnvironmentObject var state: RackBridgeState
  let snapshot: Snapshot

  var body: some View {
    let open = state.hardware.advancedOpen
    Section {
      Button { state.setHardwareView { $0.advancedOpen.toggle() } } label: {
        HStack(spacing: 6) {
          Image(systemName: "chevron.right").rotationEffect(.degrees(open ? 90 : 0)).font(.caption).foregroundStyle(.secondary)
          Text(HardwareText.advancedRow).fitsWidth()
          Spacer(minLength: 0)
        }
        .contentShape(Rectangle())
      }
      .buttonStyle(.plain)
      .accessibilityLabel("\(HardwareTitle.advanced): \(HardwareText.advancedRow)")
      .accessibilityValue(open ? "expanded" : "collapsed")
      if open {
        // An opaque container: a bare `if` is flattened into the form's rows, which drops the `.id` given outside.
        VStack(alignment: .leading, spacing: 4) {
          LiveChannel(detected: HardwarePage.detected(snapshot))
          Caption(HardwareText.liveChannelLine)
        }
        .frame(maxWidth: .infinity, alignment: .leading)
        .modifier(JumpTarget(id: HardwarePage.AdvancedTarget.live))
      }
    } header: {
      InfoTitle(HardwareTitle.advanced, info: HardwareInfo.advanced)
    }
  }
}

/// Owner's review; Phase G: Remove interface's confirmation, under the interface's row in the Audio interface section,
/// with the instances that lose ports.
private struct InterfaceRemoval: View {
  @EnvironmentObject var state: RackBridgeState
  let snapshot: Snapshot
  let device: DraftDevice

  /// The page's `removing` value while this interface's removal awaits its confirmation.
  static func key(_ device: String) -> String { "device:\(device)" }

  var body: some View {
    let page = state.hardware
    let losses = { () -> [String] in
      var d = page.draft
      d.removeDevice(device.id)
      return d.losses(ports: snapshot.studio.ports)
    }()
    VStack(alignment: .leading, spacing: 6) {
      Caption("Removes \(device.name) and every module on it." + (losses.isEmpty ? "" : " \(HardwareDraft.lossLine(losses))."),
              color: losses.isEmpty ? .secondary : .orange)
      HStack(spacing: 8) {
        // Phase G: named as the row's button it confirms (a module row's Remove is another button on the same page).
        Button(HardwareText.removeInterface) {
          state.editHardware { $0.removeDevice(device.id) }
          state.setHardwareView { $0.removing = nil }
        }
        .fixedSize()
        Button("Keep") { state.setHardwareView { $0.removing = nil } }
      }
    }
  }
}

/// Live's output channel (Live's main output on the interface Live plays on); greyed while Live plays on RackBridge's own interface.
private struct LiveChannel: View {
  @EnvironmentObject var state: RackBridgeState
  let detected: [DetectedDevice]

  var body: some View {
    let live = state.hardware.draft.liveDevice
    let empty = live.uid.isEmpty && live.name.isEmpty
    let own = state.hardware.draft.livePlaysOnOwnInterface(detected: detected)
    HStack(spacing: 6) {
      Text("Live's output channel").fitsWidth(ideal: 150)
      Spacer(minLength: 4)
      Text("\(empty ? 1 : live.channel)").monospacedDigit().fixedSize()
      Stepper("Live's output channel", value: Binding(get: { live.channel },
                                                      set: { v in state.editHardware { $0.liveDevice.channel = min(max(v, 1), 64) } }),
              in: 1...64)
        .labelsHidden()
        .disabled(own)
    }
    .help("The channel of Live's main output on the interface Live plays on.")
  }
}

/// Phase G: a module's channels in its Edit form (they were in Advanced): First output / First input and Per-jack
/// channels for a base module but a generic interface (whose form holds them); an ES-5's pair on an ES-8 or ES-3, set as
/// the ES-5 is connected (review round 1), and its two data channels on an ES-9. Phase H: their lines follow the form's
/// sentence (`HardwareText.formCaptions`).
private struct ModuleChannels: View {
  @EnvironmentObject var state: RackBridgeState
  let module: DraftModule

  var body: some View {
    VStack(alignment: .leading, spacing: 4) {
      if module.onDevice, module.type != "generic" {
        if let outs = module.outs, !outs.isEmpty { FirstChannel(module: module, inputs: false, channels: outs) }
        if let ins = module.ins, !ins.isEmpty { FirstChannel(module: module, inputs: true, channels: ins) }
        PerJackChannels(module: module)
      }
      if module.type == "es5", let pair = module.pair {
        HStack(spacing: 8) {
          Text("Pair").fixedSize()
          Spacer(minLength: 4)
          ChoiceMenu("\(module.label) pair", (1...4).map { Choice(id: "\($0)", title: "outs \(2 * $0 - 1)/\(2 * $0)") },
                     selected: "\(pair)") { id in
            state.editHardware { $0.setPair(module.id, Int(id) ?? 4) }
          }
        }
      }
      if module.type == "es5", let data = module.dataChannels, data.count == 2 {
        ForEach([0, 1], id: \.self) { k in
          HStack(spacing: 6) {
            Text(k == 0 ? "Data channel" : "Second data channel").fixedSize()
            Text(data[k] == 0 ? "off" : "\(data[k])").monospacedDigit().fixedSize()
            Stepper(k == 0 ? "Data channel" : "Second data channel",
                    value: Binding(get: { data[k] }, set: { v in
                      state.editHardware { $0.setDataChannels(module.id, left: k == 0 ? v : data[0], right: k == 1 ? v : data[1]) }
                    }), in: 0...256)
              .labelsHidden()
              .accessibilityLabel("\(module.label) \(k == 0 ? "data channel" : "second data channel")")
          }
        }
      }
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
      Caption("Not known? Enter 10, Apply, send +5 V (Rack, the output's jack, Test level) and enter twice what your meter reads")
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
