import XCTest
@testable import RackBridgeUICore

/// Instance and Rack, phase D (design §2.3, §4.2): the Rack bar from the setup draft (`HardwarePage`) and the snapshot.
/// Topology A: the ES-8 with the ES-3 and the ES-5, a MOTU; "Drums é" (2) holds ES-3 out 1, this instance (4 "Mod") holds
/// ES-3 out 2.
final class RackBarTests: XCTestCase {
  private func page(_ s: Snapshot) -> HardwarePage {
    var p = HardwarePage()
    _ = p.follow(s, busy: false)
    return p
  }

  func testNothingEditedShowsNoBar() throws {
    let s = try Fixture.snapshot(Fixture.studioA)
    XCTAssertNil(RackBar(page(s), s))
    var p = page(s)
    p.toggleHelp(HardwareTitle.audioInterface)   // view state is no edit
    p.editing = "es8"
    XCTAssertNil(RackBar(p, s))
  }

  /// An edit: checking until the plug-in's check of this very draft comes; valid then, with the losses listed (the
  /// Apply confirms them because the bar listed them, as 0.2.1's Setup section did).
  func testAnEditIsCheckedThenValidWithItsLosses() throws {
    var s = try Fixture.snapshot(Fixture.studioA)
    var p = page(s)
    p.edit { $0.remove("es3") }
    let pending = try XCTUnwrap(RackBar(p, s))
    XCTAssertEqual(pending.lines, [PanelLine(text: "Your unapplied setup changes: checking… Changes: modules.", tone: .secondary),
                                   PanelLine(text: "Apply setup removes ES-3.", tone: .warning),
                                   PanelLine(text: "Apply: Drums é (clock), Mod (cv1) lose their ports.", tone: .warning)])
    XCTAssertFalse(pending.moved)
    XCTAssertTrue(pending.canRevert)
    XCTAssertFalse(pending.canApply, "no check of this draft yet")
    _ = p.nextCheck()
    s.studio.check = StudioCheck(serial: 1, error: "")
    let valid = try XCTUnwrap(RackBar(p, s))
    XCTAssertEqual(valid.lines.first, PanelLine(text: "Your unapplied setup changes: valid. Apply setup restarts audio. Changes: modules.", tone: .normal))
    XCTAssertTrue(valid.canApply)
    if case .setStudio(_, _, _, _, let confirm) = p.applyCommand(s) { XCTAssertTrue(confirm) } else { XCTFail("not setStudio") }
  }

  func testACheckErrorAndARefusedApplyAreShownInPlainWords() throws {
    var s = try Fixture.snapshot(Fixture.studioA)
    var p = page(s)
    p.edit { $0.addExpander("esx8cv", host: "es5") }   // review h4: a module the setup can hold (a second ES-3 there has no ADAT out)
    _ = p.nextCheck()
    s.studio.check = StudioCheck(serial: 1, error: "not in this studio")
    let bar = try XCTUnwrap(RackBar(p, s))
    XCTAssertEqual(bar.lines, [PanelLine(text: "Your unapplied setup changes: not in this setup. Changes: modules.", tone: .error)])
    XCTAssertFalse(bar.canApply)
    XCTAssertTrue(bar.canRevert)
    s.commandError = "setStudio: ES-9 is not connected"
    XCTAssertEqual(RackBar(p, s)?.lines.last, PanelLine(text: "ES-9 is not connected", tone: .error), "the reason, not the command")
    s.commandError = "setStudio: not in this studio"
    XCTAssertEqual(RackBar(p, s)?.lines.last, PanelLine(text: "not in this setup", tone: .error), "StatusText.plain")
    s.commandError = "setStudio: x: on the Hardware page, use the ES-8's USB channels"
    XCTAssertEqual(RackBar(p, s)?.lines.last?.text, "x: in Rack › Edit setup, use the ES-8's USB channels")
    s.commandError = "setPort: refused"
    XCTAssertEqual(RackBar(p, s)?.lines.count, 1, "another command's refusal is the header's notice, not the bar's")
  }

  /// Addition B: every module Apply would remove is named before it, also those no instance holds a port of and those a
  /// move took out (`rewire`): the ES-3 (its ES-5 with it) loses the ADAT out it was on when the ES-8 goes standalone on
  /// another ES-8's port.
  func testEveryRemovedModuleIsNamed() throws {
    var s = try Fixture.snapshot(Fixture.studioA)
    var base = HardwareDraft.decode(s.studio.json)
    base.setHost("es5", "es3")
    s.studio.json = base.json()
    var p = page(s)
    XCTAssertNil(RackBar.removedLine(p))
    p.edit { d in
      d.modules.append(DraftModule(id: "es8-2", type: "es8", label: "ES-8 2", device: "dev1", link: "usb", outs: Array(17...24), ins: Array(13...16)))
      d.connect("es8", to: "port:es8-2", detected: [])
    }
    XCTAssertFalse(p.draft.modules.contains { $0.id == "es3" || $0.id == "es5" })
    XCTAssertEqual(RackBar.removedLine(p), "Apply setup removes ES-3, ES-5.")
    XCTAssertTrue(try XCTUnwrap(RackBar(p, s)).lines.contains(PanelLine(text: "Apply setup removes ES-3, ES-5.", tone: .warning)))
  }

  /// Review h3: a module added in this draft and taken out by a move (never applied) is named too, until it is added
  /// again or the draft is reverted: two ES-8 records on USB; an ES-3 added on the first's ADAT out; that ES-8 moved onto
  /// the second's ADAT port leaves the ES-3 no ADAT out.
  func testAnUnappliedModuleAMoveTookOutIsNamed() throws {
    var s = try Fixture.snapshot(Fixture.studioA)
    var base = HardwareDraft()
    base.devices = [DraftDevice(id: "dev1", uid: "u1", name: "ES-8"), DraftDevice(id: "dev2", uid: "u2", name: "ES-8")]
    base.addBase("es8", device: "dev1")
    base.modules.append(DraftModule(id: "es8-2", type: "es8", label: "ES-8 2", device: "dev2", link: "usb", outs: Array(1...8), ins: Array(1...4)))
    s.studio.json = base.json()
    var p = page(s)
    p.edit { _ = $0.add("es3", device: "dev1") }
    XCTAssertEqual(p.draft.modules.first { $0.id == "es3" }?.adatPort, "es8")
    XCTAssertNil(RackBar.removedLine(p), "nothing removed yet")
    p.edit { $0.connect("es8", to: "port:es8-2", detected: []) }
    XCTAssertEqual(p.draft.modules.first { $0.id == "es8" }?.adatPort, "es8-2")
    XCTAssertFalse(p.draft.modules.contains { $0.id == "es3" })
    XCTAssertEqual(RackBar.removedLine(p), "Apply setup removes ES-3.")
    XCTAssertTrue(try XCTUnwrap(RackBar(p, s)).lines.contains(PanelLine(text: "Apply setup removes ES-3.", tone: .warning)))
    XCTAssertFalse(p.draft.json().contains("ES-3"), "never written to the studio JSON")
    var again = p
    again.edit { $0.addBase("es3", device: "dev1") }
    XCTAssertNil(RackBar.removedLine(again), "added again: no longer named")
    p.revert(s)
    XCTAssertNil(RackBar.removedLine(p), "Revert starts a draft without it")
  }

  /// Review h4: a module kept across Change… whose wiring the new interface cannot have (an ES-3 on the ADAT out of a
  /// record that is exactly an ES-9) blocks Apply with the reason, in the bar and under its Connected to; connecting it
  /// elsewhere, or removing it, lets Apply through again. An aggregate whose name merely contains "ES-9" is not blocked.
  func testAWiringTheInterfaceCannotHaveBlocksApply() throws {
    var s = try Fixture.snapshot(Fixture.studioA)
    var base = HardwareDraft()
    base.devices = [DraftDevice(id: "dev1", uid: "cl-uid", name: "Clarett 8Pre")]
    s.studio.json = base.json()
    var p = page(s)
    p.edit { $0.addBase("es3", device: "dev1") }
    XCTAssertEqual(p.draft.modules.first?.outs, Array(1...8))
    p.edit { $0.replaceDevice("dev1", uid: "es9-uid", name: "ES-9") }   // Change… to an ES-9
    let why = "ES-9 has no ADAT output: choose what this ES-3 is connected to, or remove it."
    XCTAssertEqual(p.draft.impossibleWiring("es3"), why)
    _ = p.nextCheck()
    s.studio.check = StudioCheck(serial: 1, error: "")   // the plug-in's channel and rate checks pass
    XCTAssertEqual(p.state(s), .error(why))
    XCTAssertFalse(p.canApply(s))
    let bar = try XCTUnwrap(RackBar(p, s))
    XCTAssertEqual(bar.lines.first?.tone, .error)
    XCTAssertTrue(bar.lines.first?.text.hasPrefix(RackBar.error(why) + " Changes: interfaces") == true, "\(bar.lines)")
    XCTAssertFalse(bar.canApply)
    XCTAssertEqual(p.draft.connectionChoices("es3", detected: []).map(\.title), ["ADAT out of ES-9"], "nothing possible offered, its current one shown")
    var removed = p
    removed.edit { $0.remove("es3") }
    _ = removed.nextCheck()
    s.studio.check = StudioCheck(serial: 2, error: "")
    XCTAssertTrue(removed.canApply(s), "removed: Apply again")
    var moved = p
    moved.edit { d in _ = d.addDevice(uid: "cl2-uid", name: "Clarett 8Pre"); d.connect("es3", to: "dev:dev2", detected: []) }
    XCTAssertNil(moved.draft.wiringError())
    _ = moved.nextCheck()
    XCTAssertTrue(moved.canApply(s), "connected to the Clarett's ADAT out: Apply again")
    var agg = p
    agg.edit { $0.replaceDevice("dev1", uid: "agg", name: "ES-9 + Clarett") }
    XCTAssertNil(agg.draft.impossibleWiring("es3"), "an aggregate may have an ADAT port")
    // No ES-8 inside an ES-9 or NTX-8CV is offered; an ES-9 on an NTX-8CV record cannot be.
    var d = HardwareDraft()
    d.devices = [DraftDevice(id: "dev1", uid: "es9-uid", name: "ES-9"), DraftDevice(id: "dev2", uid: "ntx", name: "NTX-8CV")]
    d.modules = [DraftModule(id: "es8", type: "es8", label: "ES-8", device: "dev1", link: "adat", outs: Array(1...8), ins: Array(1...4)),
                 DraftModule(id: "es9", type: "es9", label: "ES-9", device: "dev2", outs: Array(9...16), ins: Array(1...14))]
    let titles = d.connectionChoices("es8", detected: []).map(\.title)
    XCTAssertFalse(titles.contains("USB, inside ES-9"), "\(titles)")
    XCTAssertFalse(titles.contains("USB, inside NTX-8CV"))
    XCTAssertEqual(d.impossibleWiring("es8"), "ES-9 has no ADAT output: choose what this ES-8 is connected to, or remove it.")
    XCTAssertEqual(d.impossibleWiring("es9"), "NTX-8CV is one NTX-8CV, not an aggregate: choose what this ES-9 is connected to, or remove it.")
  }

  /// Another editor applied a setup under the draft: the moved line, the two choices, no loss line, no Apply.
  func testAnotherEditorsSetupUnderTheDraftIsMoved() throws {
    let s = try Fixture.snapshot(Fixture.studioA)
    var p = page(s)
    p.edit { $0.liveDevice = DraftLiveDevice() }
    var other = s
    var d = HardwareDraft.decode(s.studio.json)
    d.remove("es3")
    other.studio.json = d.json()
    _ = p.follow(other, busy: false)
    let bar = try XCTUnwrap(RackBar(p, other))
    XCTAssertEqual(bar.lines, [PanelLine(text: HardwareText.moved, tone: .warning)])
    XCTAssertTrue(bar.moved)
    XCTAssertTrue(bar.canRevert, "Use the applied setup is always offered")
    XCTAssertFalse(bar.canApply)
    _ = p.rebase(other)   // Continue with my changes
    let kept = try XCTUnwrap(RackBar(p, other))
    XCTAssertFalse(kept.moved)
    XCTAssertEqual(kept.lines.first?.text, RackBar.checking + " Changes: Live's interface, modules.")
  }

  /// A typed, valid trim not yet committed is a change (0.2.1 review, finding 1): the bar shows; a trim stepped back to
  /// the applied value is none.
  func testATypedTrimOrABufferEditedShowsTheBar() throws {
    let s = try Fixture.snapshot(Fixture.studioA)   // dev1: trim -1.25 ms, buffer 128
    var p = page(s)
    p.typeTrim("dev1", "0.5", s)
    XCTAssertNotNil(RackBar(p, s))
    p.cancelTrim()
    XCTAssertNil(RackBar(p, s))
    p.edit(buffer: "dev1", frames: 256)
    XCTAssertNotNil(RackBar(p, s))
    p.edit(buffer: "dev1", frames: 128)
    XCTAssertNil(RackBar(p, s), "back at the applied value: nothing to apply, no bar (0.2.1's \"setup in use\")")
  }

  /// What the draft changes, by kind, on the check's line: interfaces, Live's interface, modules, timing trim, buffer.
  func testTheCheckLineNamesTheKindsOfChange() throws {
    let s = try Fixture.snapshot(Fixture.studioA)   // dev1: trim -1.25 ms, buffer 128
    func clause(_ p: HardwarePage) -> [String] { RackBar.changes(p, s) }
    XCTAssertEqual(clause(page(s)), [])
    var p = page(s)
    p.edit { $0.remove("es3"); $0.removeDevice("dev2") }
    XCTAssertEqual(clause(p), ["interfaces", "modules"])
    p.edit { $0.liveDevice = DraftLiveDevice() }
    p.edit(trim: "dev1", ms: 0.4)
    p.edit(buffer: "dev1", frames: 256)
    XCTAssertEqual(clause(p), ["interfaces", "Live's interface", "modules", "timing trim", "buffer"])
    XCTAssertEqual(RackBar.changesClause(["modules", "buffer"]), "Changes: modules, buffer.")
    XCTAssertEqual(RackBar(p, s)?.lines.first?.text,
                   "Your unapplied setup changes: checking… Changes: interfaces, Live's interface, modules, timing trim, buffer.")
    var q = page(s)
    q.edit(buffer: "dev2", frames: 256)
    XCTAssertEqual(RackBar(q, s)?.lines.first?.text, "Your unapplied setup changes: checking… Changes: buffer.")
    q.edit(buffer: "dev2", frames: nil)
    XCTAssertNil(RackBar(q, s), "back where it was: no bar")
    var m = page(s)   // moved: the line is the moved text only
    m.edit { $0.liveDevice = DraftLiveDevice() }
    var other = s
    var d = HardwareDraft.decode(s.studio.json)
    d.remove("es3")
    other.studio.json = d.json()
    _ = m.follow(other, busy: false)
    XCTAssertEqual(RackBar(m, other)?.lines, [PanelLine(text: HardwareText.moved, tone: .warning)])
  }
}
