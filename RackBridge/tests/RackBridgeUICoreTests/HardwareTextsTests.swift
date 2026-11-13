import XCTest
@testable import RackBridgeUICore

/// Hardware page 0.2.1 (step 1): the info popovers' texts are constants, one per section that has an info button, each
/// short enough for a popover (at most three sentences).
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
    let expected = ["Audio interface", "Live plays on", "Modules", "Advanced", "Timing trim", "Buffer", "Channels"]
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
                   "The modules connected to this interface, and the interface's channels each one uses. Add what you have; "
                   + "remove what you do not.")
    XCTAssertTrue(HardwareInfo.timingTrim.hasSuffix(HardwareInfo.timingTrimNoEffect),
                  "the line beside the greyed field is the info text's last sentence")
    XCTAssertEqual(HardwareInfo.timingTrimNoEffect, "It has no effect while Live plays on this interface (the Device page's Trim applies then).")
    XCTAssertEqual(sentences(HardwareInfo.timingTrimNoEffect), 1)
  }

  /// Step 2: the page's names, as the plan words them.
  func testThePagesNames() {
    XCTAssertEqual(HardwareTitle.setup, "Setup")
    XCTAssertEqual(HardwareTitle.audioInterface, "Audio interface")
    XCTAssertEqual(HardwareTitle.livePlaysOn, "Live plays on")
    XCTAssertEqual(HardwareTitle.modules, "Modules")
    XCTAssertEqual(HardwareTitle.change, "Change…")
    XCTAssertEqual(HardwareTitle.sameInterface, "The same interface")
    XCTAssertEqual(HardwareTitle.connectedBy, "Connected by")
    for title in [HardwareTitle.audioInterface, HardwareTitle.livePlaysOn, HardwareTitle.modules, HardwareTitle.advanced] {
      XCTAssertNotNil(HardwareInfo.texts[title], "\(title): the info text is filed under the section's own title")
    }
    XCTAssertEqual(HardwareInfo.portsLine, "Shows which instance uses which jack. Change jacks on each instance's own page; "
                   + "change the hardware on the Hardware page.")
  }

  /// The owner's review: plain wording, "setup" not "studio", in every text the page shows (its own lines, recovery
  /// sections, popovers, names) and the busy line of Apply.
  func testThePageSaysSetupNotStudio() {
    XCTAssertEqual(HardwareText.inUse, "This is the setup in use. Change it below; Apply restarts audio.")
    // The recovery is true with and without config.v2.json: a working setup, said under the button in plain sight.
    XCTAssertEqual(HardwareText.recover, "Start from a working setup")
    XCTAssertEqual(HardwareText.recoverLine, "Uses your settings from before 0.2.0 if they were kept, otherwise the defaults.")
    XCTAssertFalse(HardwareText.unreadableHint.contains("earlier settings"))
    XCTAssertEqual(HardwareText.refused("modules[3]: unknown type 'esx8md'"), "config.json: setup refused: modules[3]: unknown type 'esx8md'")
    XCTAssertEqual(EditorCommand.setStudio(studio: "{}", deviceTrimMs: nil, deviceBufferFrames: nil, outputTrims: nil, confirm: false).busyText,
                   "Applying the setup…")
    let texts = [HardwareText.inUse, HardwareText.moved, HardwareText.refusedTitle, HardwareText.refused("x"),
                 HardwareText.refusedReadable, HardwareText.refusedUnreadable, HardwareText.recover, HardwareText.recoverLine,
                 HardwareText.unreadableTitle, HardwareText.unreadable("x"), HardwareText.unreadableHint,
                 HardwareInfo.portsLine, HardwareDraft.emptyInterfaceLine, HardwareDraft.severalInterfacesLine,
                 HardwarePage.notConnected, HardwareDraft.describe(DecodingError.dataCorrupted(.init(codingPath: [], debugDescription: "x")))]
      + Array(HardwareInfo.texts.values)
      + [HardwareTitle.setup, HardwareTitle.audioInterface, HardwareTitle.livePlaysOn, HardwareTitle.modules, HardwareTitle.advanced]
    for t in texts { XCTAssertFalse(t.lowercased().contains("studio"), t) }
  }
}
