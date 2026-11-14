import Foundation

/// Hardware page 0.2.1: the page's names (its sections, its buttons, the Live picker's first entry).
enum HardwareTitle {
  static let audioInterface = "Audio interface"
  static let livePlaysOn = "Live plays on"
  static let modules = "Modules"
  static let advanced = "Advanced"
  static let change = "Change…"
  static let sameInterface = "The same interface"
  static let connectedBy = "Connected by"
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
  /// The one recovery (a draft of the settings from before 0.2.0, config.v2.json, else the defaults), and the line
  /// shown under it (true in both cases).
  static let recover = "Start from a working setup"
  static let recoverLine = "Uses your settings from before 0.2.0 if they were kept, otherwise the defaults."
  static let unreadableTitle = "Setup as written"
  static func unreadable(_ why: String) -> String { "The draft cannot show this setup (\(why)). As written in config.json:" }
  static let unreadableHint = "Edit config.json, or start from a working setup; the draft below starts empty."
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

  static let modules = "The modules connected to this interface, and the interface's channels each one uses. Add what you "
    + "have; remove what you do not."

  static let advanced = "Only needed when something is unusual: an interface that numbers its ADAT channels differently, "
    + "Live's main output on another channel, an ES-5 on another pair. Timing trims and buffers are in Rack › Audio and timing."

  /// The timing trim's last sentence, also shown beside the field while it has no effect.
  static let timingTrimNoEffect = "It has no effect while Live plays on this interface (the timing trim under Playing now still applies)."

  static let timingTrim = "When Live plays on another interface: shifts everything RackBridge plays on this one earlier or "
    + "later against Live's audio, on top of the timing trim under Playing now, to correct delays the interface does not "
    + "report. Measured once with a scope; leave at 0 otherwise. " + timingTrimNoEffect

  static let buffer = "The IO buffer size RackBridge sets on this interface inside Live, in frames; Own leaves the "
    + "interface's own. It is ignored while Live plays on this interface."

  static let channels = "Which of the interface's channels feeds each jack. The jacks themselves are fixed; this is for "
    + "interfaces that number their ADAT channels unusually."

  /// The rack overview's line under its cards: where jacks and the hardware are changed (it shows them, read-only).
  static let portsLine = "Shows which instance uses which jack. Change jacks on each instance's own page; change the hardware "
    + "in Rack › Edit setup."

  /// Every info text by the title of the section or field it explains.
  static let texts: [String: String] = [
    HardwareTitle.audioInterface: audioInterface, HardwareTitle.livePlaysOn: livePlaysOn, HardwareTitle.modules: modules,
    HardwareTitle.advanced: advanced,
    "Timing trim": timingTrim, "Buffer": buffer, "Channels": channels,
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
    let apply = "3. Under \(HardwareTitle.livePlaysOn), choose the interface Live plays on. Then press Apply setup."
    // No interface record in the draft: the lines stand inside the Audio interface section, and Modules is not on the page
    // until an interface is added, so each line says what is there when it is read.
    if draft.devices.isEmpty {
      // With no interface detected (the section then shows no Add row, only "No audio interface is connected."), there
      // is nothing to press Add on yet.
      let first = HardwarePage.detected(s).isEmpty ? "1. Connect the interface RackBridge plays on, then add it below."
        : "1. Press Add next to the interface RackBridge plays on (below)."
      return [first,
              "2. \(HardwareTitle.modules) appears then: remove what you do not have and add what you do.", apply]
    }
    return ["1. Press \(HardwareTitle.change) and choose the interface RackBridge plays on.",
            "2. Under \(HardwareTitle.modules), remove what you do not have and add what you do.", apply]
  }
}
