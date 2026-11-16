import Foundation

/// Hardware page 0.2.1: the page's names (its sections, its buttons, the Live picker's first entry).
enum HardwareTitle {
  static let audioInterface = "Audio interface"
  static let livePlaysOn = "Live plays on"
  static let modules = "Modules"
  static let advanced = "Advanced"
  static let change = "Change…"
  static let sameInterface = "The same interface"
  /// Phase H: the first field of every module's Edit form, and an ES-6's second (where its lightpipe goes).
  static let connectedTo = "Connected to"
  static let lightpipeTo = "Lightpipe to"
}

/// Hardware page 0.2.1 (owner's review): the page's own lines, in plain words ("setup", never "studio": that stays the
/// code's and config.json's term).
enum HardwareText {
  /// T18-1: the setup changed under a started draft; phase D: the Rack bar's line, naming its two buttons (design §2.3).
  static let moved = "Another RackBridge applied a setup since you started editing. Applying your unapplied setup changes "
    + "later replaces the modules and interfaces it applied."
  static let refusedTitle = "Setup refused"
  /// The engine's reason as written, but for the page names `StatusText.pageNames` translates.
  static func refused(_ reason: String) -> String { "config.json: setup refused: \(StatusText.pageNames(reason))" }
  static let refusedReadable = "The file is left as it is, and the draft below shows its setup as read. Nothing is saved until "
    + "a valid Apply."
  static let refusedUnreadable = "The file is left as it is (shown as written below). Nothing is saved until a valid Apply."
  /// The one recovery (a draft of the settings from before 0.2.0, config.v2.json, else, Phase G, an empty setup), and the
  /// line shown under it (true in both cases; review round 1: it no longer promises a working setup).
  static let recover = "Start a new draft"
  static let recoverLine = "Uses your settings from before 0.2.0 if they were kept; otherwise the draft starts empty. Nothing is "
    + "applied until Apply setup."
  static let unreadableTitle = "Setup as written"
  static func unreadable(_ why: String) -> String { "The draft cannot show this setup (\(why)). As written in config.json:" }
  static let unreadableHint = "Edit config.json, or start a new draft; the draft below starts empty."

  // Phase G (setup for anyone's rig): the first-run and Add texts, read by someone who has never seen the owner's rig.
  /// Under the Audio interface section's empty line when nothing is connected: the dead end, stated.
  static let noneConnected = "No audio interface is connected. Connect one: modules are added to an interface, so none can be "
    + "added before."
  /// A connected interface's Add row, for one RackBridge does not recognise by its name, and its second choice (the
  /// interface's own jacks as a generic interface, design §4.5).
  static let addAsInterface = "Add as interface"
  static let addOwnJacks = "Add, using its own jacks (DC-coupled)…"
  /// Under an Add row's own-jacks button: when it fits.
  static let ownJacksLine = "Only for DC-coupled outputs that can send steady voltages."
  /// Under the empty Audio interface section's first line, above the connected devices: what the list is, and what it
  /// leaves out.
  static let detectedDevicesLine = "These are the audio devices your Mac sees. An ES-8 or ES-9 connected by USB is its own device "
    + "here. A module wired by ADAT or by a header cable is not listed: choose the interface it is wired to, then add the module "
    + "under Modules."
  /// Phase H: Connected to for an ES-8 or ES-9 that is a USB audio device of its own.
  static let usbOwn = "USB (its own audio device)"
  /// Phase H: under Connected to or Lightpipe to when it names an interface's own ADAT port: RackBridge cannot see one.
  static func adatUnknown(_ interface: String) -> String {
    "RackBridge cannot see whether \(interface) has an ADAT port: keep this only if it has one."
  }
  /// Phase H: under Connected to when RackBridge chose the wiring itself (`wiringToConfirm`: the engine's v4 migration
  /// among several, or `rewire` moving the module with what it hangs on), and its button.
  static let wiringToConfirm = "RackBridge chose this wiring automatically: check it."
  static let wiredSo = "It is wired so"
  /// Phase H: beside the line of guessed channels: they are right as they are.
  static let channelsChecked = "Channels checked"
  /// The Add a module menu's generic entry: the interface's own jacks.
  static let ownJacks = "Its own jacks (DC-coupled)…"
  /// Under a module's channel fields in its Edit form: when to touch them.
  static let channelsLine = "Change these only if the module is wired to other channels of the interface than shown."
  /// Under an ES-8's channel fields while it is connected by ADAT: the channels are the interface's own.
  static func adatLine(_ interface: String) -> String {
    "Over ADAT the channels are \(interface)'s own: set the first output and input to the channels it gives its ADAT port."
  }
  /// Under the same, one plain line: the defaults are the first free channels, not the interface's ADAT numbers. An ES-3
  /// always sits on an ADAT port, so its channels are a guess too: the line says whose they are and where to check.
  static func adatCheckLine(_ type: String, interface: String) -> String {
    if type == "es3" {
      return "These are the next free outputs of \(interface). Check which outputs your interface sends over ADAT (its manual lists them)."
    }
    return "Check these against your interface's ADAT channel numbers."
  }
  /// Phase H: under an ES-3 on an ES-8's ADAT out: its guessed channels and how to check them (an ES-8 has 16 USB
  /// outputs, eight of them its own jacks; Expert Sleepers' pages do not number the rest).
  static let es8AdatOutLine = "An ES-8's outputs 9–16 should be its ADAT out (after its own eight jacks). Check with a test level "
    + "(Rack, the jack, Test level)."
  /// Phase H: under an ES-6 on an ES-8: its lightpipe output into the ES-8's ADAT input (12 USB inputs, four of them its
  /// own jacks; not numbered by Expert Sleepers either).
  static let es8AdatInLine = "Its lightpipe output goes into the ES-8's ADAT input, which should be the ES-8's inputs 5–12 (after its "
    + "own four). Check: patch a steady voltage into its in 1 and look at RackBridge Input."
  /// Phase H, Task 5: under a module whose channels are a bank its interface names ADAT.
  static func namedAdatLine(_ interface: String) -> String {
    "These are the channels \(interface) names ADAT (from its channel names). Check them: a test level on an output, a steady "
      + "voltage on an input (RackBridge Input shows it)."
  }
  /// Phase H: under a standalone ES-8 on another ES-8's ADAT port.
  static let es8StandaloneLine = "On an ES-8's ADAT port: its outputs should be that ES-8's outputs 9–16 and its inputs the first four "
    + "of that ES-8's inputs 5–12. Check with a test level (Rack, the jack, Test level)."
  /// Phase H: under an ES-6 on any other interface.
  static func es6AdatInLine(_ interface: String) -> String {
    "Its lightpipe output goes into an ADAT input of \(interface): these are its next free inputs. Check which inputs your interface "
      + "gives its ADAT input (its manual lists them)."
  }
  /// The captions under a base module's channel fields in its Edit form: an ES-8 over ADAT, the interface's own channels,
  /// then the check line while the channels are the editor's guess (`HardwareDraft.guessed`: added or reconnected in this
  /// draft, not edited since); an ES-3 or ES-6 (Phase H), for a guess the check line (on an ES-8 on USB, the ES-8's likely
  /// ADAT channels), else which channels it uses; the others, when to touch the fields.
  static func channelCaptions(for m: DraftModule, in d: HardwareDraft, detected: [DetectedDevice] = []) -> [String] {
    let interface = d.devices.first { $0.id == m.device }?.name ?? "the interface"
    let guessed = d.guessed.contains(m.id)
    let onEs8 = m.adatPort != nil   // Phase H: recorded on an ES-8's ADAT port
    // Task 5: a guess taken from the banks the interface names ADAT says so.
    let named = !onEs8 && d.onNamedAdatChannels(m.id, detected: detected)
    switch m.type {
    case "es8" where m.link == "adat" && onEs8:
      return guessed ? [es8StandaloneLine] : ["Outputs \(HardwareDraft.runs(m.outs ?? [])), inputs \(HardwareDraft.runs(m.ins ?? [])) of \(interface)."]
    case "es8" where m.link == "adat":
      return [adatLine(interface)] + (guessed ? [named ? namedAdatLine(interface) : adatCheckLine("es8", interface: interface)] : [])
    case "es3":
      if !guessed { return ["Outputs \(HardwareDraft.runs(m.outs ?? [])) of \(interface)."] }
      return [onEs8 ? es8AdatOutLine : named ? namedAdatLine(interface) : adatCheckLine("es3", interface: interface)]
    case "es6":
      if !guessed { return ["Inputs \(HardwareDraft.runs(m.ins ?? [])) of \(interface)."] }
      return [onEs8 ? es8AdatInLine : named ? namedAdatLine(interface) : es6AdatInLine(interface)]
    default: return [channelsLine]
    }
  }
  /// Review round 1: under an ES-5's Pair in its Edit form: the pair is how the ES-5 is connected, which no software
  /// sees (on an ES-3 its jumper, factory outputs 7/8: docs/plans/2026-11-06-m7-module-chains.md §3), and what the
  /// host's outputs then carry (the engine's table: the pair's first output, both with an expander on header 4–6).
  static func pairLine(host: String, hostType: String, pair: Int) -> String {
    let how = hostType == "es3" ? " (on an ES-3 the ES-5's jumper picks the pair; factory: outputs 7 and 8)" : ""
    return "Set it as the ES-5 is connected to \(host)\(how). \(host)'s output \(2 * pair - 1) (and \(2 * pair) with an expander on "
      + "header 4, 5 or 6) then carries the ES-5's data, not CV."
  }
  /// Review round 1: under an ES-5's data channels on an ES-9 (the engine's kDefaultEs9Es5Channels, its USB channels 7/8).
  static let es9DataLine = "The ES-9's channels that carry the ES-5's data: 7 and 8 on an ES-9 alone, moved up with it inside an "
    + "aggregate device whose first channels are another interface's."
  /// Phase H: the lines under a module's fields in its Edit form, after the sentence of what it uses: a base module's
  /// channel captions (a generic interface's are in its own form), an ES-5's pair line on an ES-8 or ES-3 or its data line
  /// on an ES-9; none for an expander.
  static func formCaptions(for m: DraftModule, in d: HardwareDraft, detected: [DetectedDevice] = []) -> [String] {
    if m.onDevice { return m.type == "generic" ? [] : channelCaptions(for: m, in: d, detected: detected) }
    guard m.type == "es5" else { return [] }
    if let pair = m.pair {
      let host = d.modules.first { $0.id == m.host }
      return [pairLine(host: host?.label ?? m.host ?? "its host", hostType: host?.type ?? "", pair: pair)]
    }
    return m.dataChannels == nil ? [] : [es9DataLine]
  }
  /// Phase H: the lines under a module's Connected to (and an ES-6's Lightpipe to): the migration's request to confirm
  /// the wiring it chose (`wiringToConfirm`); for an interface's own ADAT port, that RackBridge cannot see one.
  static func connectionCaptions(for m: DraftModule, in d: HardwareDraft) -> [String] {
    var out: [String] = []
    if m.wiringToConfirm == true { out.append(wiringToConfirm) }
    let ids = [d.connection(m.id)?.id, d.lightpipe(m.id)?.id].compactMap { $0 }
    if let device = m.device, ids.contains(where: { $0.hasPrefix("dev:") || $0.hasPrefix("adat:") }) {
      out.append(adatUnknown(d.devices.first { $0.id == device }?.name ?? device))
    }
    return out
  }
  /// Under Live's output channel in Advanced.
  static let liveChannelLine = "The channel of Live's main output on the interface Live plays on. RackBridge reads it only to "
    + "line its timing up with Live's audio; with Live on the same interface it is not used."
  /// Advanced's disclosure row: what it holds.
  static let advancedRow = "Live's output channel"
  /// Change… under modules the chosen interface cannot hold (`HardwareDraft.misfit`): the two ways on.
  static let keepModules = "Keep the modules"
  static let startEmpty = "Start this interface empty"
  /// "Start this interface empty"'s confirmation button.
  static let removeModules = "Remove these modules"
  /// The interface row's removal (Phase G: in the Audio interface section, beside Change…).
  static let removeInterface = "Remove interface"
}

/// Hardware page 0.2.1: the texts the page's info buttons show inline under their title (`InfoButton`, `InfoHelpText`),
/// one per section or field that needs one, each at most three sentences; the page itself stays short.
enum HardwareInfo {
  /// An info text's longest length in characters (three sentences under a title at 396 pt).
  static let maxLength = 400

  static let audioInterface = "The audio interface RackBridge sends CV through. RackBridge opens it itself, so nothing has to be "
    + "routed in Live. It can be a module with its own USB connection (an ES-8, ES-9 or NTX-8CV), an audio interface with a "
    + "module on its ADAT ports, a DC-coupled interface of your own, or an aggregate device."

  static let livePlaysOn = "The interface chosen in Live's Settings › Audio. A plug-in is not told which one that is, so it is "
    + "set here. When it is not the interface above, RackBridge reads its clock to keep the CV in time with Live's audio, and "
    + "the instances pause for about a second after Apply."

  static let modules = "The modules connected to this interface. A module you add opens with what it is connected to and the "
    + "channels it uses; change them there if yours is wired differently."

  static let advanced = "Rarely needed: the channel of Live's main output when it is not the interface's first. Timing trims "
    + "and buffers are in Rack › Audio and timing."

  /// The timing trim's last sentence, also shown beside the field while it has no effect.
  static let timingTrimNoEffect = "It has no effect while Live plays on this interface (the timing trim under Playing now still applies)."

  static let timingTrim = "When Live plays on another interface: shifts everything RackBridge plays on this one earlier or "
    + "later against Live's audio, on top of the timing trim under Playing now, to correct delays the interface does not "
    + "report. Measured once with a scope; leave at 0 otherwise. " + timingTrimNoEffect

  static let buffer = "The IO buffer size RackBridge sets on this interface inside Live, in frames; Own leaves the "
    + "interface's own. It is ignored while Live plays on this interface."

  /// The rack overview's line under its cards: where jacks and the hardware are changed (it shows them, read-only).
  static let portsLine = "Shows which instance uses which jack. Change jacks on each instance's own page; change the hardware "
    + "in Rack › Edit setup."

  /// Every info text by the title of the section or field it explains.
  static let texts: [String: String] = [
    HardwareTitle.audioInterface: audioInterface, HardwareTitle.livePlaysOn: livePlaysOn, HardwareTitle.modules: modules,
    HardwareTitle.advanced: advanced,
    "Timing trim": timingTrim, "Buffer": buffer,
  ]
}

/// Edit setup while the setup's interface is not connected (design §2.4: the first use, whose default setup names an
/// interface that is not here, and an unplugged cable alike; the offline notice's own predicate, `RackProblem.offline`)
/// or the setup has none (`RackProblem.noInterface`, review round 1 of phase E): three numbered lines over the Audio
/// interface section, naming the controls the page has (Change… on the interface's row; the section's Add when the draft
/// has no interface record). None otherwise: they go as soon as the interface plays, or when another problem takes
/// precedence (refused, lost). No new state: the draft is the one Edit setup edits.
enum SetupSteps {
  static func lines(_ s: Snapshot, draft: HardwareDraft) -> [String] {
    switch RackProblem(s) {
    case .offline?, .noInterface?: break
    default: return []
    }
    let live = "Under \(HardwareTitle.livePlaysOn), choose the interface Live plays on."
    let apply = " Then press Apply setup."
    // The lines follow the page's sections: Audio interface, Live plays on, Modules; Apply setup last.
    // No interface record in the draft (Phase G: a new install's setup): the lines stand inside the Audio interface
    // section over the connected interfaces' Add rows; Modules appears once one is added.
    if draft.devices.isEmpty {
      // With no interface detected (the section then shows no Add row, only `HardwareText.noneConnected`), there is
      // nothing to add yet.
      let first = HardwarePage.detected(s).isEmpty ? "1. Connect the audio interface RackBridge plays on. It is listed below once connected."
        : "1. Below, add the interface RackBridge plays on: an ES-8 or ES-9 with its module in one step, any other as an interface."
      return [first, "2. " + live,
              "3. After adding the interface, add its modules under \(HardwareTitle.modules). Each opens with what it is "
                + "connected to and the channels it uses: change them if yours differ." + apply]
    }
    // Phase G: an interface added to a setup that had none (a new install): Live plays on and its modules remain.
    if case .noInterface? = RackProblem(s), let d = draft.devices.first {
      return ["1. " + live,
              "2. Under \(HardwareTitle.modules), add each module connected to \(d.name.isEmpty ? d.id : d.name). Each opens with "
                + "what it is connected to and the channels it uses: change them if yours differ." + apply]
    }
    return ["1. Press \(HardwareTitle.change) and choose the interface RackBridge plays on.", "2. " + live,
            "3. Under \(HardwareTitle.modules), remove what you do not have and add what you do." + apply]
  }
}
