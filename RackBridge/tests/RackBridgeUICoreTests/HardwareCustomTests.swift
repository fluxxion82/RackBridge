import XCTest
@testable import RackBridgeUICore

/// Hardware page 0.2.1 (step 5b): which fields are "custom" (not the ordinary value), from the draft and the effective
/// trims and buffers; Advanced opens by itself once when the page appears (and after Revert or a completed Apply) if
/// its own field is (Phase G: Live's channel only; a module's channels and an ES-5's pair moved to its Edit form, a trim
/// and a buffer to Audio and timing in phase D).
final class HardwareCustomTests: XCTestCase {
  /// Topology A (snapshot-studio-a: the ES-8 on USB, the ES-3, the ES-5, a MOTU with a generic interface), its config's
  /// trim and buffer cleared: nothing custom.
  func plain() throws -> Snapshot {
    let url = try XCTUnwrap(Bundle.module.url(forResource: "snapshot-studio-a", withExtension: "json", subdirectory: "Fixtures"))
    var s = try Snapshot.decode(Data(contentsOf: url))
    s.config.deviceTrimMs = [:]
    s.config.deviceBufferFrames = [:]
    return s
  }

  /// Topology A with Live's main output on channel 3 of the Clarett: the custom field Advanced holds.
  func customChannels() throws -> Snapshot {
    var s = try plain()
    var d = HardwareDraft.decode(s.studio.json)
    d.liveDevice.channel = 3
    s.studio.json = d.json()
    return s
  }

  func page(_ s: Snapshot) -> HardwarePage {
    var p = HardwarePage()
    _ = p.follow(s, busy: false)
    return p
  }

  func testTheOrdinarySetupHasNothingCustom() throws {
    let s = try plain()
    let c = page(s).custom(s)
    XCTAssertFalse(c.any, "\(c)")
    XCTAssertFalse(c.module("generic"), "a generic interface's channels have no default: never custom")
  }

  func testEachComparison() throws {
    var s = try plain()
    s.config.deviceTrimMs = ["dev1": -0.45]
    var c = page(s).custom(s)
    XCTAssertEqual(c.trims, ["dev1"])
    XCTAssertTrue(c.device("dev1"))
    XCTAssertTrue(c.any)
    s = try plain()
    s.config.deviceBufferFrames = ["dev1": 128]
    c = page(s).custom(s)
    XCTAssertEqual(c.buffers, ["dev1"])
    // The edits count, not only the config: an edited trim back at 0 is ordinary again.
    var p = page(try plain())
    p.edit(trim: "dev1", ms: 0.2)
    XCTAssertEqual(p.custom(try plain()).trims, ["dev1"])
    p.edit(trim: "dev1", ms: 0)
    XCTAssertFalse(p.custom(try plain()).any)
    // Live's channel, only for a named interface (the empty record's channel is not written).
    p.edit { $0.liveDevice.channel = 3 }
    XCTAssertTrue(p.custom(try plain()).liveChannel)
    p.edit { $0.liveDevice = DraftLiveDevice() }
    p.edit { $0.liveDevice.channel = 3 }
    XCTAssertFalse(p.custom(try plain()).liveChannel)
    // A module's channels, and the ES-5's pair.
    p = page(try plain())
    p.edit { $0.setFirstChannel("es3", inputs: false, first: 17) }
    XCTAssertEqual(p.custom(try plain()).channels, ["es3"])
    XCTAssertTrue(p.custom(try plain()).module("es3"))
    p.edit { $0.setChannel("es3", inputs: false, jack: 1, channel: 9) }
    p.edit { $0.setFirstChannel("es3", inputs: false, first: 9) }
    XCTAssertFalse(p.custom(try plain()).any, "back on its run")
    p.edit { $0.setPair("es5", 3) }
    XCTAssertEqual(p.custom(try plain()).pairs, ["es5"])
  }

  /// The USB defaults are ordinary, the ES-3 after the ES-8 on USB too: each module is compared with the draft's own
  /// default computed without it. Phase G: an ES-8 over ADAT has no default to be custom against, behind any interface.
  func testTheUsbDefaultsAndTheModuleLeftOut() {
    var clarett = HardwareDraft()
    clarett.devices = [DraftDevice(id: "dev1", uid: "cl", name: "Clarett 8Pre")]
    clarett.addBase("es8", device: "dev1", link: "adat")
    clarett.addExpander("es5", host: "es8")
    clarett.setFirstChannel("es8", inputs: false, first: 11)
    clarett.setFirstChannel("es8", inputs: true, first: 13)
    XCTAssertEqual(clarett.modules[0].outs, Array(11...18))
    XCTAssertTrue(clarett.customChannels().isEmpty, "an ES-8 over ADAT: never custom, at 11–18 / 13–16 or anywhere")
    var usb = HardwareDraft()
    usb.devices = [DraftDevice(id: "dev1", uid: "es8", name: "ES-8")]
    usb.addBase("es8", device: "dev1")
    usb.addBase("es3", device: "dev1")
    XCTAssertTrue(usb.customChannels().isEmpty, "an ES-8 on USB at 1–8 / 1–4 and the ES-3 at 9–16")
    usb.setFirstChannel("es8", inputs: true, first: 5)
    XCTAssertEqual(usb.customChannels(), ["es8"])
    // The M6 file: an ES-8 on USB with the Clarett's channels.
    var m6 = HardwareDraft()
    m6.devices = [DraftDevice(id: "dev1", uid: "", name: "ES-8")]
    m6.modules = [DraftModule(id: "es8", type: "es8", label: "ES-8", device: "dev1", link: "usb", outs: Array(11...18), ins: Array(13...16))]
    XCTAssertEqual(m6.customChannels(), ["es8"])
  }

  /// Phase D: a custom trim or buffer is marked (on its interface's row) but no longer opens Advanced.
  func testATrimOrABufferNoLongerOpensAdvanced() throws {
    var s = try plain()
    s.config.deviceTrimMs = ["dev1": -0.45]
    s.config.deviceBufferFrames = ["dev2": 64]
    var p = page(s)
    XCTAssertTrue(p.custom(s).any)
    XCTAssertFalse(p.custom(s).advanced)
    XCTAssertTrue(p.custom(s).device("dev1"), "the interface's mark stays")
    p.appeared(s)
    XCTAssertFalse(p.advancedOpen)
    var q = page(s)
    q.edit { $0.liveDevice.channel = 3 }
    XCTAssertTrue(q.custom(s).advanced)
    var r = page(s)
    r.edit { $0.setPair("es5", 2); $0.setFirstChannel("es8", inputs: true, first: 5) }
    XCTAssertFalse(r.custom(s).advanced, "Phase G: a pair or channels are in the module's Edit form")
    XCTAssertTrue(r.custom(s).module("es5"))
  }

  func testAdvancedOpensOnceWhenThePageAppears() throws {
    let custom = try customChannels()
    var p = page(custom)
    XCTAssertFalse(p.advancedOpen, "not before the page appears")
    p.appeared(custom)
    XCTAssertTrue(p.advancedOpen, "a custom field opens it")
    p.advancedOpen = false   // the user closes it
    _ = p.follow(custom, busy: false)
    XCTAssertFalse(p.advancedOpen, "a snapshot never reopens it")
    p.appeared(custom)
    XCTAssertFalse(p.advancedOpen, "still on the page: the user's choice stands")
    p.left()
    p.appeared(custom)
    XCTAssertTrue(p.advancedOpen, "the page shown again: decided again")
    // Nothing custom: it stays closed, and the user's own open stands across snapshots.
    let plainSnap = try plain()
    var q = page(plainSnap)
    q.appeared(plainSnap)
    XCTAssertFalse(q.advancedOpen)
    q.advancedOpen = true
    _ = q.follow(custom, busy: false)
    XCTAssertTrue(q.advancedOpen, "a snapshot never closes it")
  }

  func testTheFirstSnapshotDecidesWhenThePageAppearedWithout() throws {
    let custom = try customChannels()
    var p = HardwarePage()
    p.appeared(nil)
    XCTAssertFalse(p.advancedOpen)
    _ = p.follow(custom, busy: false)
    XCTAssertTrue(p.advancedOpen, "decided by the first snapshot")
  }

  func testRevertAndACompletedApplyDecideAgain() throws {
    let custom = try customChannels()
    var p = page(custom)
    p.appeared(custom)
    p.advancedOpen = false
    p.edit { $0.remove("es3") }
    p.revert(custom)
    XCTAssertTrue(p.advancedOpen, "Revert: decided again")
    p.advancedOpen = false
    p.edit { $0.remove("es3") }
    _ = p.nextCheck()
    var after = custom
    after.studio.check = StudioCheck(serial: 1, error: "")
    p.applied()
    var d = HardwareDraft.decode(custom.studio.json)
    d.remove("es3")
    after.studio.json = d.json()
    _ = p.follow(after, busy: false)
    XCTAssertTrue(p.advancedOpen, "a completed Apply: decided again")
    // An Apply the plug-in refused keeps the user's choice.
    p.advancedOpen = false
    p.edit { $0.remove("es5") }
    p.applied()
    var refused = after
    refused.commandError = "setStudio: refused"
    _ = p.follow(refused, busy: false)
    XCTAssertFalse(p.advancedOpen)
  }
}
