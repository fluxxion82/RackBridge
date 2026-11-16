import XCTest
@testable import RackBridgeUICore

/// Instance and Rack, phase C (design §2.2, §4.2): one jack's page from a snapshot: holder, range, volts or "not shown",
/// the output trim, an input's meter and trim, Previous and Next within the module, a jack of another interface.
final class JackDetailTests: XCTestCase {
  private func detail(_ s: Snapshot, _ port: String) throws -> JackDetail { try XCTUnwrap(JackDetail(s, port: port), port) }

  func testAFreeOutput() throws {
    let d = try detail(try Fixture.snapshot(Fixture.studioA), "es8.out3")
    XCTAssertEqual(d.label, "ES-8 out 3")
    XCTAssertEqual(d.kind, .output)
    XCTAssertEqual(d.holder, "Free: no instance uses it.")
    XCTAssertEqual(d.range, "±10 V")
    XCTAssertEqual(d.volts, "not shown", "no reading for it in this snapshot: never 0 V")
    XCTAssertEqual(d.trim, OutputTrimTarget(port: "es8.out3", title: "ES-8 out 3 · ±10 V", testVolts: 5, reserved: nil))
    XCTAssertNil(d.meter)
    XCTAssertFalse(d.trimsInput)
    XCTAssertNil(d.elsewhere)
    XCTAssertEqual(d.previous, "es8.out2")
    XCTAssertEqual(d.next, "es8.out4")
  }

  /// This instance's output with its volts; another instance's; the volts are not shown while the interface stops.
  func testHeldOutputs() throws {
    var s = try Fixture.snapshot(Fixture.studioA)   // instance 4 "Mod" holds ES-3 out 2 at −2.5 V
    let mine = try detail(s, "es3.out2")
    XCTAssertEqual(mine.holder, "Held by Mod (this instance) · CV · CV 1")
    XCTAssertEqual(mine.volts, CvVolts.text(-2.5))
    XCTAssertEqual(try detail(s, "es3.out1").holder, "Held by Drums é · Clock", "role and signal the same word: said once")
    s.bridge.state = .stopped
    XCTAssertEqual(try detail(s, "es3.out2").volts, "not shown", "a stopped interface: no reading")
  }

  func testATestLevelAndAnInputTrimsReference() throws {
    var s = try Fixture.snapshot(Fixture.running)   // instance 7 "Clock A"
    s.studio.ports[2].owner = PortOwner(instanceId: 7, label: "Clock A", role: "calibrate", signal: "test")
    s.studio.ports[1].owner = PortOwner(instanceId: 9, label: "Bass", role: "calibrate", signal: "reference")
    XCTAssertEqual(try detail(s, "es8.out3").holder, "Held by Clock A (this instance) for a test level.")
    XCTAssertEqual(try detail(s, "es8.out2").holder, "Held by Bass as an input trim's reference.")
  }

  func testTheEs5DataJack() throws {
    let d = try detail(try Fixture.snapshot(Fixture.studioA), "es8.out7")
    XCTAssertEqual(d.holder, "Carries the ES-5's data while the ES-5 is on; nothing else can use it.")
    XCTAssertNil(d.trim, "never trimmed or tested: no test level and trim block, the reason once")
    XCTAssertEqual(d.volts, "not shown")
  }

  /// A reserved output for another reason ("not mapped"): the same, one line.
  func testAReservedOutputOffersNoTrim() throws {
    var s = try Fixture.snapshot(Fixture.studioA)
    let i = try XCTUnwrap(s.studio.ports.firstIndex { $0.name == "es8.out3" })
    s.studio.ports[i].available = false
    let d = try detail(s, "es8.out3")
    XCTAssertNil(d.trim)
    XCTAssertEqual(d.holder, "Reserved: not mapped.")
  }

  /// A test level armed on this jack: "Sending now" reads it (the snapshot has no reading of what a test sends).
  func testSendingNowWhileATestLevelIsArmed() throws {
    var s = try Fixture.snapshot(Fixture.studioA)
    s.test = TestLevel(port: "es8.out3", volts: 5)
    XCTAssertEqual(try detail(s, "es8.out3").volts, "+5 V (test level)")
    s.test = TestLevel(port: "es8.out3", volts: -5, pending: true)
    XCTAssertEqual(try detail(s, "es8.out3").volts, "\u{2212}5 V (test level, pending)", "requested, not at the rack yet")
    s.test = TestLevel(port: "es8.out2", volts: 5)
    XCTAssertEqual(try detail(s, "es8.out3").volts, "not shown", "another jack's level is not this one's")
  }

  /// A gate: its holder only; Previous and Next stop at the module's ends.
  func testAGate() throws {
    let s = try Fixture.snapshot(Fixture.running)
    let first = try detail(s, "es5.gate1")
    XCTAssertEqual(first.kind, .gate)
    XCTAssertEqual(first.holder, "Held by Clock A (this instance) · Clock")
    XCTAssertNil(first.range)
    XCTAssertNil(first.volts)
    XCTAssertNil(first.trim)
    XCTAssertNil(first.previous, "the module's first jack")
    XCTAssertEqual(first.next, "es5.gate2")
    XCTAssertNil(try detail(s, "es5.gate8").next, "the module's last jack")
  }

  /// An input of the instance's interface: who reads it, its meter, the inputs' lines, the trim offered; Previous from
  /// the first input is the module's last output (the module's jacks in the table's order: outputs, then inputs).
  func testAnInput() throws {
    let s = try Fixture.snapshot(Fixture.running)
    let d = try detail(s, "es8.in1")
    XCTAssertEqual(d.kind, .input)
    XCTAssertEqual(d.holder, "Read by Bass, Lead é.")
    XCTAssertEqual(d.range, "±10 V")
    XCTAssertNil(d.volts)
    XCTAssertNil(d.trim)
    XCTAssertEqual(d.meter, InputsModel(s).rows[0])
    XCTAssertTrue(d.trimsInput)
    XCTAssertEqual(d.previous, "es8.out8")
    XCTAssertEqual(d.next, "es8.in2")
    XCTAssertNil(try detail(s, "es8.in4").next)
    XCTAssertEqual(try detail(s, "es8.in3").holder, "No route reads it.")
  }

  /// While the inputs are off the input says so and offers Turn on (`InputsModel`); the trim is still offered (its
  /// Start explains why it cannot start).
  func testAnInputWhileTheInputsAreOff() throws {
    let d = try detail(try Fixture.snapshot(Fixture.studioA), "es8.in1")
    XCTAssertEqual(d.inputLines.map(\.text), ["Off until a route reads an input (turning them on restarts the audio once)."])
    XCTAssertTrue(d.turnOn)
    XCTAssertFalse(d.retry)
    XCTAssertTrue(d.trimsInput)
  }

  /// Design §2.2: while the inputs are switched off (`inputs.allowed` false) the input says so and offers Turn inputs on,
  /// which sends the Device page switch's command (EditorCoreJackTests); `requestInputs` is not offered (the editor and
  /// the plug-in refuse it while the switch is off). Once the switch is on, the allowed-but-idle input offers Turn on.
  func testAnInputWhileTheInputsAreSwitchedOff() throws {
    var s = try Fixture.snapshot(Fixture.studioA)
    s.inputs.allowed = false
    let off = try detail(s, "es8.in1")
    XCTAssertEqual(off.inputLines.map(\.text), ["The inputs are switched off: no route reads them."])
    XCTAssertTrue(off.allowInputs)
    XCTAssertFalse(off.turnOn)
    XCTAssertFalse(off.retry)
    s.inputs.allowed = true
    let on = try detail(s, "es8.in1")
    XCTAssertFalse(on.allowInputs)
    XCTAssertTrue(on.turnOn, "allowed, no route reads them yet: today's Turn on")
    s.instanceId = 0
    XCTAssertFalse(try detail(s, "es8.in1").allowInputs, "no instance slot: no command")
    XCTAssertFalse(try detail(s, "es8.out1").allowInputs, "an output offers no input switch")
  }

  /// A jack of another interface: its holder and why it has no test level, trim or meter here.
  func testAJackOfAnotherInterface() throws {
    let s = try Fixture.snapshot(Fixture.studioA)   // the instance plays on dev1 (ES-8); the MOTU is dev2
    let out = try detail(s, "generic.out1")
    XCTAssertEqual(out.range, "±8.5 V")
    XCTAssertNil(out.volts)
    XCTAssertNil(out.trim)
    XCTAssertEqual(out.elsewhere,
                   "On UltraLite-mk5: test levels, trims and meters work on the interface this instance plays on (ES-8).")
    let input = try detail(s, "generic.in1")
    XCTAssertEqual(input.holder, "Cannot be read: AC-coupled: cannot carry CV.")
    XCTAssertNil(input.meter)
    XCTAssertFalse(input.trimsInput)
  }

  /// A Cv12 output (an ESX-8CV): no range and no reading (the snapshot has no Cv12 telemetry), its trim offered.
  func testACv12Output() throws {
    var s = try Fixture.snapshot(Fixture.studioA)
    s.studio.ports.append(StudioPort(name: "esx8cv.out1", label: "ESX-8CV out 1", kind: "cv12", module: "esx8cv", device: "dev1"))
    let d = try detail(s, "esx8cv.out1")
    XCTAssertNil(d.range)
    XCTAssertEqual(d.volts, "not shown")
    XCTAssertEqual(d.trim?.testVolts, 5)
    XCTAssertNil(d.previous)
    XCTAssertNil(d.next)
  }

  func testAPortTheSetupLacksHasNoDetail() throws {
    XCTAssertNil(JackDetail(try Fixture.snapshot(Fixture.studioA), port: "es9.out1"))
  }
}
