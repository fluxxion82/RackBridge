import XCTest
@testable import RackBridgeUICore

/// Hardware page 0.2.1 (step 1): the info texts are constants, one per section that has an info button, each short (at
/// most three sentences); since the review in Live they open inline under their title.
final class HardwareTextsTests: XCTestCase {
  /// Sentences: each ends with ".", "?" or "!" followed by a space or the end ("±5.33" or "Settings › Audio" do not end one).
  func sentences(_ text: String) -> Int {
    let t = text.trimmingCharacters(in: .whitespaces)
    var n = 0
    let chars = Array(t)
    for (i, c) in chars.enumerated() where c == "." || c == "?" || c == "!" {
      if i == chars.count - 1 || chars[i + 1] == " " { n += 1 }
    }
    return n
  }

  func testEverySectionWithAnInfoButtonHasAShortText() {
    let expected = ["Audio interface", "Live plays on", "Modules", "Advanced", "Timing trim", "Buffer"]
    XCTAssertEqual(Set(HardwareInfo.texts.keys), Set(expected), "one text per section with an info button")
    for (section, text) in HardwareInfo.texts {
      XCTAssertFalse(text.isEmpty, section)
      XCTAssertTrue((1...3).contains(sentences(text)), "\(section): \(sentences(text)) sentences, at most 3")
      XCTAssertLessThanOrEqual(text.count, HardwareInfo.maxLength, "\(section): \(text.count) characters")
      XCTAssertTrue(text.hasSuffix("."), "\(section): ends a sentence")
    }
  }

  func testTheTextsSayWhatThePlanSays() {
    XCTAssertEqual(HardwareInfo.audioInterface,
                   "The audio interface RackBridge sends CV through. RackBridge opens it itself, so nothing has to be routed "
                   + "in Live. It can be a module with its own USB connection (an ES-8, ES-9 or NTX-8CV), an audio interface "
                   + "with a module on its ADAT ports, a DC-coupled interface of your own, or an aggregate device.")
    XCTAssertEqual(HardwareInfo.livePlaysOn,
                   "The interface chosen in Live's Settings › Audio. A plug-in is not told which one that is, so it is set "
                   + "here. When it is not the interface above, RackBridge reads its clock to keep the CV in time with "
                   + "Live's audio, and the instances pause for about a second after Apply.")
    XCTAssertEqual(HardwareInfo.modules,
                   "The modules connected to this interface. A module you add opens with what it is connected to and the "
                   + "channels it uses; change them there if yours is wired differently.")
    XCTAssertTrue(HardwareInfo.timingTrim.hasSuffix(HardwareInfo.timingTrimNoEffect),
                  "the line beside the greyed field is the info text's last sentence")
    XCTAssertEqual(HardwareInfo.timingTrimNoEffect, "It has no effect while Live plays on this interface (the timing trim under Playing now still applies).")
    XCTAssertTrue(HardwareInfo.timingTrim.contains("on top of the timing trim under Playing now"),
                  "review round 1: the bridge adds the process-wide trim to an interface's own")
    XCTAssertEqual(HardwareInfo.advanced, "Rarely needed: the channel of Live's main output when it is not the interface's "
                   + "first. Timing trims and buffers are in Rack › Audio and timing.")
    XCTAssertEqual(sentences(HardwareInfo.timingTrimNoEffect), 1)
  }

  /// The channel captions of a base module's Edit form: the check line only for channels the editor guessed in this draft
  /// (added, and not edited since); a saved map, or one the user changed, is stated plainly.
  func testChannelCaptionsSayWhenChannelsAreAGuess() {
    var d = HardwareDraft()
    d.devices = [DraftDevice(id: "dev1", uid: "u", name: "Clarett 8Pre")]
    d.addBase("es3", device: "dev1")
    d.addBase("es8", device: "dev1")
    d.addBase("es9", device: "dev1")
    let caps = { (k: Int) in HardwareText.channelCaptions(for: d.modules[k], in: d) }
    // Newly added: the guess lines.
    XCTAssertEqual(caps(0), ["These are the next free outputs of Clarett 8Pre. Check which outputs your interface sends over ADAT "
                             + "(its manual lists them)."])
    XCTAssertEqual(caps(1), [HardwareText.adatLine("Clarett 8Pre"), "Check these against your interface's ADAT channel numbers."])
    XCTAssertEqual(caps(2), [HardwareText.channelsLine], "an ES-9: unchanged")
    // Edited after adding: plain lines.
    d.setFirstChannel("es3", inputs: false, first: 11)
    XCTAssertEqual(caps(0), ["Outputs 11–18 of Clarett 8Pre."])
    d.setChannel("es8", inputs: true, jack: 1, channel: 13)
    XCTAssertEqual(caps(1), [HardwareText.adatLine("Clarett 8Pre")])
    // Loaded from the applied setup: plain lines, whatever the channels.
    let loaded = HardwareDraft.decode(d.json())
    XCTAssertTrue(loaded.guessed.isEmpty)
    XCTAssertEqual(HardwareText.channelCaptions(for: loaded.modules[0], in: loaded),
                   ["Outputs 11–18 of Clarett 8Pre."])
    XCTAssertEqual(HardwareText.channelCaptions(for: loaded.modules[1], in: loaded),
                   [HardwareText.adatLine("Clarett 8Pre")])
    var u = HardwareDraft()
    u.devices = [DraftDevice(id: "dev1", uid: "u", name: "ES-8")]
    u.addBase("es8", device: "dev1")
    XCTAssertEqual(HardwareText.channelCaptions(for: u.modules[0], in: u),
                   [HardwareText.channelsLine], "USB: unchanged")
    XCTAssertFalse(u.guessed.contains("es8"), "the catalogue's channels are not a guess")
    // A removed module's flag goes with it; the draft's equality and JSON ignore the flags.
    d.remove("es3")
    XCTAssertFalse(d.guessed.contains("es3"))
    // Review round 2: the guess is part of the setup, written to config.json, so it survives Apply.
    var a = d, b = d
    a.guessed = ["es8"]; b.guessed = []
    XCTAssertNotEqual(a, b)
    XCTAssertEqual(HardwareDraft.decode(a.json()).guessed, ["es8"])
  }

  /// Phase H: an ES-6's channels are a guess too (its lightpipe output goes into an ADAT input), and an ES-3 or ES-6 on an
  /// ES-8 on USB gets the ES-8's likely ADAT channels; edited, each is stated plainly.
  func testEs6AndEs8AdatGuessLines() {
    var d = HardwareDraft()
    d.devices = [DraftDevice(id: "dev1", uid: "u", name: "Clarett 8Pre")]
    d.addBase("es8", device: "dev1", link: "adat")
    d.addBase("es6", device: "dev1")
    XCTAssertEqual(HardwareText.channelCaptions(for: d.modules[1], in: d),
                   ["Its lightpipe output goes into an ADAT input of Clarett 8Pre: these are its next free inputs. Check which "
                    + "inputs your interface gives its ADAT input (its manual lists them)."])
    d.setFirstChannel("es6", inputs: true, first: 13)
    XCTAssertEqual(HardwareText.channelCaptions(for: d.modules[1], in: d), ["Inputs 13–18 of Clarett 8Pre."])
    var u = HardwareDraft()
    u.devices = [DraftDevice(id: "dev1", uid: "u", name: "ES-8")]
    u.addBase("es8", device: "dev1")
    u.addBase("es3", device: "dev1")
    u.addBase("es6", device: "dev1")
    XCTAssertEqual(HardwareText.channelCaptions(for: u.modules[1], in: u),
                   ["An ES-8's outputs 9–16 should be its ADAT out (after its own eight jacks). Check with a test level (Rack, "
                    + "the jack, Test level)."])
    XCTAssertEqual(HardwareText.channelCaptions(for: u.modules[2], in: u),
                   ["Its lightpipe output goes into the ES-8's ADAT input, which should be the ES-8's inputs 5–12 (after its "
                    + "own four). Check: patch a steady voltage into its in 1 and look at RackBridge Input."])
    var moved = u
    moved.devices.append(DraftDevice(id: "dev2", uid: "c", name: "Clarett 8Pre"))
    moved.setFirstChannel("es3", inputs: false, first: 9)
    XCTAssertEqual(HardwareText.channelCaptions(for: moved.modules[1], in: moved), ["Outputs 9–16 of ES-8."])
    moved.setAdatPort("es3", "dev:dev2")
    XCTAssertEqual(HardwareText.channelCaptions(for: moved.modules[1], in: moved),
                   ["These are the next free outputs of Clarett 8Pre. Check which outputs your interface sends over ADAT (its "
                    + "manual lists them)."], "moved by Connected to: a guess again")
  }

  /// Phase H: the lines under a module's fields in its Edit form, after the sentence of what it uses: the channel captions
  /// of a base module (not a generic interface: its own form), the pair line of an ES-5 on an ES-8 or ES-3, the data line
  /// of one on an ES-9; nothing for an expander.
  func testFormCaptions() {
    var d = HardwareDraft()
    d.devices = [DraftDevice(id: "dev1", uid: "u", name: "ES-8"), DraftDevice(id: "dev2", uid: "n", name: "ES-9")]
    d.addBase("es8", device: "dev1")
    d.addBase("es3", device: "dev1")
    d.addExpander("es5", host: "es3")
    d.addExpander("esx8gt", host: "es5")
    d.addBase("es9", device: "dev2")
    d.addExpander("es5", host: "es9")
    _ = d.addGeneric(device: "dev1", outs: 1, ins: 0, outVolts: 10, inVolts: nil)
    func captions(_ id: String) -> [String] { HardwareText.formCaptions(for: d.modules.first { $0.id == id }!, in: d) }
    XCTAssertEqual(captions("es8"), [HardwareText.channelsLine])
    XCTAssertEqual(captions("es3"), [HardwareText.es8AdatOutLine])
    XCTAssertEqual(captions("es5"), [HardwareText.pairLine(host: "ES-3", hostType: "es3", pair: 4)])
    XCTAssertEqual(captions("es5-2"), [HardwareText.es9DataLine])
    XCTAssertEqual(captions("esx8gt"), [])
    XCTAssertEqual(captions("generic"), [])
  }

  /// Phase H: the lines under Connected to: "if it has one" for an interface's own ADAT port (RackBridge cannot see one),
  /// the migration's request to confirm; none for an ES-8's port or a header. An ES-6's form also has its channel lines.
  func testConnectionCaptions() {
    var c = HardwareDraft()
    c.devices = [DraftDevice(id: "dev1", uid: "cl", name: "Clarett 8Pre")]
    c.addBase("es8", device: "dev1")
    c.addBase("es3", device: "dev1")
    c.addBase("es6", device: "dev1")
    func lines(_ d: HardwareDraft, _ id: String) -> [String] { HardwareText.connectionCaptions(for: d.modules.first { $0.id == id }!, in: d) }
    XCTAssertEqual(lines(c, "es8"), [HardwareText.adatUnknown("Clarett 8Pre")])
    XCTAssertEqual(lines(c, "es3"), [HardwareText.adatUnknown("Clarett 8Pre")])
    XCTAssertEqual(lines(c, "es6"), [HardwareText.adatUnknown("Clarett 8Pre")], "its lightpipe into the Clarett's own ADAT input")
    XCTAssertEqual(HardwareText.formCaptions(for: c.modules[2], in: c), [HardwareText.es6AdatInLine("Clarett 8Pre")])
    var u = HardwareDraft()
    u.devices = [DraftDevice(id: "dev1", uid: "u", name: "ES-8")]
    u.addBase("es8", device: "dev1")
    u.addBase("es3", device: "dev1")
    XCTAssertEqual(lines(u, "es3"), [], "an ES-8's ADAT out exists")
    u.modules[1].wiringToConfirm = true
    XCTAssertEqual(lines(u, "es3"), [HardwareText.wiringToConfirm])
    XCTAssertEqual(HardwareText.wiringToConfirm, "This was filled in when your setup was updated to record its wiring: check it.")
  }

  /// The empty Audio interface section says what its list of devices is and what it leaves out.
  func testTheDetectedDevicesLine() {
    XCTAssertEqual(HardwareText.detectedDevicesLine,
                   "These are the audio devices your Mac sees. An ES-8 or ES-9 connected by USB is its own device here. A module "
                   + "wired by ADAT or by a header cable is not listed: choose the interface it is wired to, then add the module "
                   + "under Modules.")
    XCTAssertFalse(HardwareText.detectedDevicesLine.lowercased().contains("studio"))
  }

  /// Step 2: the page's names, as the plan words them.
  func testThePagesNames() {
    XCTAssertEqual(HardwareTitle.audioInterface, "Audio interface")
    XCTAssertEqual(HardwareTitle.livePlaysOn, "Live plays on")
    XCTAssertEqual(HardwareTitle.modules, "Modules")
    XCTAssertEqual(HardwareTitle.change, "Change…")
    XCTAssertEqual(HardwareText.adatCheckLine("es8", interface: "X"), "Check these against your interface's ADAT channel numbers.")
    XCTAssertEqual(HardwareText.ownJacksLine, "Only for DC-coupled outputs that can send steady voltages.")
    XCTAssertEqual(HardwareTitle.sameInterface, "The same interface")
    XCTAssertEqual(HardwareTitle.connectedTo, "Connected to")
    for title in [HardwareTitle.audioInterface, HardwareTitle.livePlaysOn, HardwareTitle.modules, HardwareTitle.advanced] {
      XCTAssertNotNil(HardwareInfo.texts[title], "\(title): the info text is filed under the section's own title")
    }
    XCTAssertEqual(HardwareInfo.portsLine, "Shows which instance uses which jack. Change jacks on each instance's own page; "
                   + "change the hardware in Rack › Edit setup.")
  }

  /// The owner's review: plain wording, "setup" not "studio", in every text the page shows (its own lines, recovery
  /// sections, popovers, names) and the busy line of Apply.
  func testThePageSaysSetupNotStudio() {
    XCTAssertEqual(HardwareText.moved, "Another RackBridge applied a setup since you started editing. Applying your unapplied "
                   + "setup changes later replaces the modules and interfaces it applied.")
    XCTAssertEqual(RackBar.keep, "Continue with my changes")
    XCTAssertEqual(RackBar.useApplied, "Use the applied setup")
    // The recovery is true with and without config.v2.json (Phase G: a new draft, empty without it), said in plain sight.
    XCTAssertEqual(HardwareText.recover, "Start a new draft")
    XCTAssertEqual(HardwareText.recoverLine, "Uses your settings from before 0.2.0 if they were kept; otherwise the draft starts "
                   + "empty. Nothing is applied until Apply setup.")
    XCTAssertFalse(HardwareText.unreadableHint.contains("earlier settings"))
    XCTAssertEqual(HardwareText.refused("modules[3]: unknown type 'esx8md'"), "config.json: setup refused: modules[3]: unknown type 'esx8md'")
    // Instance and Rack, phase A: the engine's reason as written, but for the page name it ends with.
    XCTAssertEqual(HardwareText.refused("ES-8 over USB … (outs 11–18, ins 13–16): on the Hardware page, use the ES-8's USB channels"),
                   "config.json: setup refused: ES-8 over USB … (outs 11–18, ins 13–16): in Rack › Edit setup, use the ES-8's USB channels")
    XCTAssertEqual(EditorCommand.setStudio(studio: "{}", deviceTrimMs: nil, deviceBufferFrames: nil, outputTrims: nil, confirm: false).busyText,
                   "Applying the setup…")
    let texts = [RackBar.checking, RackBar.valid, RackBar.revert, RackBar.apply, RackBar.keep, RackBar.useApplied, HardwareText.moved, HardwareText.refusedTitle, HardwareText.refused("x"),
                 HardwareText.refusedReadable, HardwareText.refusedUnreadable, HardwareText.recover, HardwareText.recoverLine,
                 HardwareText.unreadableTitle, HardwareText.unreadable("x"), HardwareText.unreadableHint,
                 HardwareInfo.portsLine, HardwareDraft.emptyInterfaceLine, HardwareDraft.severalInterfacesLine,
                 HardwarePage.notConnected, HardwareDraft.describe(DecodingError.dataCorrupted(.init(codingPath: [], debugDescription: "x")))]
      + Array(HardwareInfo.texts.values)
      + [HardwareTitle.audioInterface, HardwareTitle.livePlaysOn, HardwareTitle.modules, HardwareTitle.advanced]
    for t in texts { XCTAssertFalse(t.lowercased().contains("studio"), t) }
  }

  /// Review: the engine's and the bridge's diagnostics are shown in the page's words, at the presentation boundary only
  /// (the snapshot keeps them raw): known phrases, never a blanket replace.
  func testDiagnosticsAreShownInPlainWords() {
    XCTAssertEqual(StatusText.plain("config.json: studio refused: device output 1 is mapped twice", refused: "device output 1 is mapped twice"),
                   "config.json: setup refused: device output 1 is mapped twice")
    XCTAssertEqual(StatusText.plain("config: the studio has no device"), "no audio interface chosen yet", "Phase G: a new install")
    XCTAssertEqual(StatusText.plain("draftFromMigrated: the studio is not refused"), "draftFromMigrated: the setup is not refused")
    XCTAssertEqual(StatusText.plain("setOutputTrim: es9.out1 is not a level output of this studio"),
                   "setOutputTrim: es9.out1 is not a level output of this setup")
    XCTAssertEqual(StatusText.plain("not in this studio"), "not in this setup")
    XCTAssertEqual(StatusText.plain("device 'Studio One Interface' not found"), "device 'Studio One Interface' not found",
                   "a device or label may hold the word")
    var b = BridgeStatus()
    b.state = .error
    b.error = "config.json: studio refused: x"
    XCTAssertEqual(StatusText.statusLine(b, refused: "x"), "Error · config.json: setup refused: x", "the header pill and the Bridge row")
    var s = Snapshot()
    s.studio.devices = [StudioDeviceStatus(id: "dev1", uid: "u", name: "ES-8", status: "error", error: "config: the studio has no device")]
    XCTAssertEqual(HardwarePage.statusLine(DraftDevice(id: "dev1", uid: "u", name: "ES-8"), s), "no audio interface chosen yet")
    XCTAssertEqual(PortTable.errorLine(port: "es9.out1", reason: "not in this studio"), "es9.out1: not in this setup")
    XCTAssertFalse(StatusText.plain("config.json: studio refused: x", refused: "x").contains("studio"))
    for raw in ["config: the studio has no device", "draftFromMigrated: the studio is not refused",
                "setOutputTrim: p is not a level output of this studio", "not in this studio"] {
      XCTAssertFalse(StatusText.plain(raw).lowercased().contains("studio"), raw)
    }
  }

  /// Confirmation: only the engine messages' fixed frames are translated (anchored as each is built: a prefix, a suffix,
  /// the whole text); labels, device names, paths and port names inside them stay as they are.
  func testTheTranslationLeavesLabelsAndPathsAlone() {
    for label in ["not in this studio", "the studio", "studio refused"] {
      let ports = [StudioPort(name: "es8.out1", label: "\(label) out 1", kind: "level", module: "es8", device: "dev1", channel: 1, voltsFs: 10)]
      XCTAssertEqual(PortTable.errorLine(port: "es8.out1", reason: "taken by Bass (pitch1)", in: ports),
                     "\(label) out 1 is taken by Bass (Pitch 1)", label)
      XCTAssertEqual(PortTable.errorLine(port: "es8.out1", reason: "ES-5 data", in: ports), "\(label) out 1 carries the ES-5's data", label)
      XCTAssertEqual(PortTable.errorLine(port: "es8.out1", reason: "not in this studio", in: ports), "\(label) out 1: not in this setup", label)
      XCTAssertEqual(StatusText.plain("config.json: studio refused: \(label): its data output (ES-8 out 7) is not mapped",
                                      refused: "\(label): its data output (ES-8 out 7) is not mapped"),
                     "config.json: setup refused: \(label): its data output (ES-8 out 7) is not mapped", label)
      XCTAssertEqual(StatusText.plain("device '\(label)' not found"), "device '\(label)' not found", label)
      var s = Snapshot()
      s.studio.devices = [StudioDeviceStatus(id: "dev1", uid: "u", name: label, status: "error", error: "'\(label)' is not connected")]
      XCTAssertEqual(HardwarePage.statusLine(DraftDevice(id: "dev1", uid: "u", name: label), s), "'\(label)' is not connected", label)
    }
    XCTAssertEqual(StatusText.plain("config.json: studio refused: cannot read /Users/me/studio refused/the studio/config.json",
                                    refused: "cannot read /Users/me/studio refused/the studio/config.json"),
                   "config.json: setup refused: cannot read /Users/me/studio refused/the studio/config.json", "a path stays")
    XCTAssertEqual(PortTable.errorLine(port: "es9.out1", reason: "es9.out1 — not in this studio"), "es9.out1: es9.out1 — not in this setup",
                   "a port claim's reason (wants.h: <port> — <reason>), recognised with its own port")
    XCTAssertEqual(StatusText.plain("not in this studio out 1 is gone"), "not in this studio out 1 is gone", "no frame: untouched")
  }

  /// Confirmation: a name interpolated at a message's anchored end is never translated. Per frame: the refused prefix
  /// (bridge messages that start with a device name, "<name> buffer too large…") is translated only as the bridge builds
  /// it, prefix + the snapshot's refused reason; the "<port> — not in this studio" claim only with its own port; the
  /// resolver's cross-device reason ends with a device name; setOutputTrim's suffix follows one port id.
  func testANameAtAnAnchorIsNeverTranslated() {
    // An interface named "A — not in this studio", an input route on interface B (studio_table.cpp inputReason).
    var s = Snapshot()
    s.studio.unresolved["es9.in3"] = "on B; this instance plays on A — not in this studio"
    XCTAssertEqual(RouteText.source("es9.in3", s), "es9.in3 (on B; this instance plays on A — not in this studio)")
    XCTAssertEqual(PortTable.errorLine(port: "es9.in3", reason: "es9.in3 — on B; this instance plays on A — not in this studio"),
                   "es9.in3: es9.in3 — on B; this instance plays on A — not in this studio")
    // A device named like the refused frame, at the start of "<name> buffer too large…".
    let name = "config.json: studio refused: X"
    XCTAssertEqual(StatusText.plain("\(name) buffer too large for Live's block (256 frames against 64)", refused: nil),
                   "\(name) buffer too large for Live's block (256 frames against 64)")
    XCTAssertEqual(StatusText.plain("\(name) buffer too large for Live's block (256 frames against 64)", refused: "other"),
                   "\(name) buffer too large for Live's block (256 frames against 64)")
    var b = BridgeStatus()
    b.state = .error
    b.error = "\(name) buffer too large"
    XCTAssertEqual(StatusText.statusLine(b, refused: nil), "Error · \(name) buffer too large")
    // setOutputTrim: only one port id between its prefix and its suffix.
    XCTAssertEqual(StatusText.plain("setOutputTrim: a b is not a level output of this studio"),
                   "setOutputTrim: a b is not a level output of this studio", "not the frame the plug-in builds")
  }

  /// Review in Live: the info texts open inline under their title (no popover covering the row); pressing again closes
  /// it, several may be open, Escape closes them all; view state only.
  func testInlineHelpIsViewState() throws {
    let url = try XCTUnwrap(Bundle.module.url(forResource: "snapshot-studio-a", withExtension: "json", subdirectory: "Fixtures"))
    let s = try Snapshot.decode(Data(contentsOf: url))
    var p = HardwarePage()
    _ = p.follow(s, busy: false)
    XCTAssertTrue(p.helpOpen.isEmpty, "closed by default")
    p.toggleHelp(HardwareTitle.audioInterface)
    p.toggleHelp(HardwarePage.helpKey("Timing trim", device: "dev1"))
    XCTAssertEqual(p.helpOpen, [HardwareTitle.audioInterface, "Timing trim.dev1"])
    XCTAssertFalse(p.changed(s), "nothing to apply")
    p.toggleHelp(HardwareTitle.audioInterface)
    XCTAssertEqual(p.helpOpen, ["Timing trim.dev1"], "pressing again closes it")
    XCTAssertTrue(p.closeAllHelp(), "Escape: one was open")
    XCTAssertTrue(p.helpOpen.isEmpty)
    XCTAssertFalse(p.closeAllHelp(), "nothing open: Escape is not taken")
  }
}
