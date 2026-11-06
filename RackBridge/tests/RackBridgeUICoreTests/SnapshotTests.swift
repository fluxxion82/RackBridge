import XCTest
@testable import RackBridgeUICore

/// The plug-in's own output: `rackbridge::plugin::snapshotJson()` (RackBridge/snapshot_json.cpp) wrote these
/// files, and tests/snapshot_golden.cpp (run by tests/run_snapshot_golden.sh from `check.sh --plugin`) fails as
/// soon as that function's output differs from them by a byte. Decoding them here ties the Swift decoder to the
/// bytes the plug-in sends.
enum Fixture {
  static let running = "snapshot-running"
  static let noDevice = "snapshot-no-device"
  static let calibration = "snapshot-calibration"
  static let listen = "snapshot-listen"
  static let captureFailed = "snapshot-capture-failed"
  static let routes = "snapshot-routes"
  static let inputsFailed = "snapshot-inputs-failed"
  static let modulators = "snapshot-modulators"
  static let all = [running, noDevice, calibration, listen, captureFailed, routes, inputsFailed, modulators]

  /// The inputs every panel fixture lists: the Clarett 8Pre Thunderbolt's twenty (measured 2026-10-29), then the ES-8.
  static let inputDevices = [
    InputDevice(device: "Clarett 8Pre", uid: "AppleUSBAudioEngine:Focusrite:Clarett 8Pre:1:1",
                channels: (1...8).map { "Input \($0)" } + ["S/PDIF 1", "S/PDIF 2", "Loop 1", "Loop 2"] + (1...8).map { "ADAT \($0)" }),
    InputDevice(device: "ES-8", uid: "ES-8:uid", channels: ["In 1", "In 2", "In 3", "In 4"]),
  ]

  static func data(_ name: String) throws -> Data {
    let url = try XCTUnwrap(Bundle.module.url(forResource: name, withExtension: "json", subdirectory: "Fixtures"),
                            "fixture \(name).json is not bundled")
    return try Data(contentsOf: url)
  }

  static func snapshot(_ name: String) throws -> Snapshot { try Snapshot.decode(data(name)) }

  /// The fixture as a JSON object tree (JSONSerialization), for the key checks.
  static func object(_ name: String) throws -> [String: Any] {
    try XCTUnwrap(try JSONSerialization.jsonObject(with: data(name)) as? [String: Any])
  }
}

final class SnapshotTests: XCTestCase {
  func testDecodesThePlugInsRunningSnapshot() throws {
    let s = try Fixture.snapshot(Fixture.running)
    XCTAssertEqual(s.schema, 6)
    XCTAssertEqual(s.instanceId, 7)
    XCTAssertEqual(s.hostSampleRate, 48000)
    XCTAssertEqual(s.hostBlockSize, 512)
    XCTAssertEqual(s.lastBlockFrames, 256)
    XCTAssertEqual(s.lastCycleOffset, 256)
    XCTAssertEqual(s.stateLoads, 0)
    XCTAssertEqual(try Fixture.snapshot(Fixture.modulators).stateLoads, 2, "M6: the state-load count")
    XCTAssertEqual(try Fixture.snapshot(Fixture.modulators).restoreSerial, 7, "M6: the last restore's serial")
    XCTAssertEqual(try Snapshot.decode(Data(#"{"schema":6}"#.utf8)).restoreSerial, 0, "optional: missing reads 0")
    XCTAssertEqual(try Snapshot.decode(Data(#"{"schema":6}"#.utf8)).stateLoads, 0, "optional: missing reads 0 (no schema bump)")
    XCTAssertEqual(s.commandError, "setPort: unknown port \"es9.out1\"")
    XCTAssertEqual(s.instance.version, 2)
    XCTAssertEqual(s.instance.role, "clock")
    XCTAssertEqual(s.instance.label, "Clock A")
    XCTAssertFalse(s.instance.labelFollowsTrack)
    XCTAssertEqual(s.instance.clock, ClockSettings(clockPort: "es5.gate1", runPort: "es5.gate2", resetPort: "es8.out7"))
    XCTAssertEqual(s.portErrors, ["reset": "ES-5 data"])
    let b = s.bridge
    XCTAssertEqual(b.state, .running)
    XCTAssertEqual(b.device, "Clarett 8Pre")
    XCTAssertEqual(b.error, "")
    XCTAssertEqual(b.warning, "silence not confirmed before stop")
    XCTAssertEqual(b.sampleRate, 48000)
    XCTAssertEqual(b.bufferFrames, 512)
    XCTAssertEqual(b.generation, 3)
    XCTAssertEqual(b.instances, 2)
    XCTAssertEqual(b.clocks, 2)
    XCTAssertEqual(b.refused, 13)
    XCTAssertEqual(b.fenced, 14)
    XCTAssertEqual(b.clockActive, true)
    XCTAssertEqual(b.renderOrder, BridgeStatus.afterHost)
    XCTAssertEqual([b.late, b.lateAnchors, b.dropped, b.overloads, b.badCycles, b.pushFailures, b.zombies],
                   [1, 2, 3, 4, 5, 6, 7])
    XCTAssertEqual(b.cycles, 123_456_789)
    XCTAssertEqual(b.rejected, 8)
    XCTAssertEqual(b.evicted, 9)
    XCTAssertEqual(b.lastEviction, Eviction(port: "es8.out7", instanceId: 2, label: "Drums é", reason: "ES-5 data"))
    XCTAssertTrue(b.restartRequested)
    XCTAssertEqual(b.rewinds, 10)
    XCTAssertEqual(b.registryRevision, 11)
    XCTAssertEqual(s.config, StudioConfig(deviceName: "Clarett", es5Enabled: true, trimMs: -0.4,
                                          es8OutScale: [1, 1.02, 1, 1, 1, 1, 1, 1],
                                          es8OutOffset: [0, -0.001, 0, 0, 0, 0, 0, 0]))
    XCTAssertEqual(s.ports.map(\.id), PortRef.all.map(\.id))
    XCTAssertEqual(s.ports[0].owner, PortOwner(instanceId: 2, label: "Drums é", role: "clock", signal: "clock"))
    XCTAssertEqual(s.ports[6].reserved, "ES-5 data")
    XCTAssertEqual(s.ports[8].owner, PortOwner(instanceId: 7, label: "Clock A", role: "clock", signal: "clock"))
    XCTAssertEqual(s.ports[9].owner?.signal, "run")
    XCTAssertEqual(s.ports.filter { $0.owner == nil && $0.reserved == nil }.count, 12)
    XCTAssertEqual(s.devices, ["Clarett 8Pre", "MacBook Pro Speakers"])

    // Schema 2: the Voice and CV settings (kept while the role is Clock), the producer, the test level, the library.
    let v = s.instance.voice
    XCTAssertEqual(v.mode, "poly")
    XCTAssertTrue(v.legato)
    XCTAssertEqual(v.voices, 3)
    XCTAssertEqual(v.slots.count, 4)
    XCTAssertEqual(v.slots[1], VoiceSlot(pitchPort: "es8.out2", gatePort: "es5.gate2", table: "out2 Cwejman VCO-6 green",
                                         tableOutput: "es8.out3", auxPort: "es8.out6"))
    XCTAssertEqual(v.slots[0], VoiceSlot(pitchPort: "es8.out3", gatePort: nil, table: ""))
    XCTAssertEqual(v.slots[2], VoiceSlot(pitchPort: "es8.out4", gatePort: nil, table: ""))
    XCTAssertEqual(v.slots[3], VoiceSlot())
    XCTAssertEqual(v.velocityPort, "es8.out5")
    XCTAssertEqual(v.velocityRange, "8v")
    XCTAssertNil(v.modPort)
    XCTAssertEqual(v.modSource, "aftertouch")
    XCTAssertEqual(s.instance.cv.slots.count, 8)
    XCTAssertEqual(s.instance.cv.slots[7], CvSlot(port: "es8.out8", range: "pm10", slewMs: 250))
    XCTAssertEqual(s.instance.cv.slots[0], CvSlot(port: nil, range: "0to5", slewMs: 5))
    XCTAssertEqual(s.producer, ProducerStatus(overflow: 12, activeVoices: 2, settingsPushFailures: 1))
    XCTAssertEqual(s.test, TestLevel(out: 3, volts: 5.0, pending: false))
    XCTAssertEqual(s.calibrations, ["Linear check", "out2 Cwejman VCO-6 green"])

    // Schema 3: the panel opened on voice 1 while a Voice, aborted when the role went to Clock in the fine pass.
    let c = s.calibration
    XCTAssertEqual(c.voice, 1)
    XCTAssertEqual(c.phase, .aborted)
    XCTAssertFalse(c.asking)
    XCTAssertEqual(c.inputs, Fixture.inputDevices)
    XCTAssertNil(c.listen, "the capture stopped at the abort")
    XCTAssertEqual(c.sweep, SweepStatus(step: 37, of: 131, volts: 0.25, hz: 329.6,
                                        points: [CurvePoint(volts: -4, cents: -12.5), CurvePoint(volts: 0, cents: 3.25),
                                                 CurvePoint(volts: 0.25, cents: 4)],
                                        drift: 0.75))
    XCTAssertNil(c.result)
    XCTAssertEqual(c.error, "roleChanged")
    XCTAssertNil(c.errorDetail)
    XCTAssertNil(c.holder, "the hold went back at the abort")
    XCTAssertNil(c.library)

    // What the editor makes of it.
    XCTAssertEqual(StatusText.statusLine(b), "Running · Clarett 8Pre · 48 kHz · 512 frames")
    XCTAssertEqual(StatusText.blockLine(s), "Live block 512 · device buffer 512 · last block 256 · offset 256")
    XCTAssertEqual(Notices.list(for: s).map(\.id), ["command", "rewind", "bridgeWarning"])
    let rows = PortTable.rows(ports: s.ports, thisInstance: s.instanceId, es5Enabled: s.config.es5Enabled, signal: "reset")
    XCTAssertEqual(rows.first { $0.id == "es8.out1" }?.selectable, false)
    // This instance holds es5.gate1 for another signal than reset.
    XCTAssertEqual(rows.first { $0.id == "es5.gate1" }?.selectable, false)
  }

  func testDecodesThePlugInsNoDeviceSnapshot() throws {
    let s = try Fixture.snapshot(Fixture.noDevice)
    XCTAssertEqual(s.instanceId, 1)
    XCTAssertEqual(s.hostSampleRate, 44100)
    XCTAssertEqual(s.hostBlockSize, 512)
    XCTAssertEqual(s.lastBlockFrames, 0)
    XCTAssertEqual(s.lastCycleOffset, 0)
    XCTAssertNil(s.commandError)
    XCTAssertEqual(s.instance, InstanceState())
    XCTAssertTrue(s.portErrors.isEmpty)
    XCTAssertEqual(s.bridge.state, .stopped)
    XCTAssertEqual(s.bridge.device, "Clarett")
    XCTAssertEqual(s.bridge.error, "")
    XCTAssertEqual(s.bridge.sampleRate, 0)
    XCTAssertEqual(s.bridge.bufferFrames, 0)
    XCTAssertEqual(s.bridge.generation, 0)
    XCTAssertEqual(s.bridge.instances, 1)
    XCTAssertEqual(s.bridge.renderOrder, "unknown")
    XCTAssertNil(s.bridge.lastEviction)
    XCTAssertFalse(s.bridge.restartRequested)
    XCTAssertEqual(s.bridge.registryRevision, 0)
    XCTAssertEqual(s.config, StudioConfig())
    XCTAssertEqual(s.bridge.clocks, 0)
    XCTAssertFalse(s.bridge.clockActive)
    XCTAssertEqual(s.producer, ProducerStatus())
    XCTAssertNil(s.test)
    XCTAssertTrue(s.calibrations.isEmpty)
    XCTAssertTrue(s.devices.isEmpty)
    XCTAssertEqual(s.ports.map(\.id), PortRef.all.map(\.id))
    XCTAssertTrue(s.ports.allSatisfy { $0.owner == nil })
    XCTAssertEqual(s.ports.compactMap(\.reserved), ["ES-5 data"])
    XCTAssertEqual(s.calibration, CalibrationStatus(), "the panel closed, nothing held, nothing selected")

    XCTAssertEqual(StatusText.statusLine(s.bridge), "Stopped · Clarett")
    XCTAssertEqual(StatusText.blockLine(s), "Live block 512 · device buffer – · last block – · offset 0")
    XCTAssertTrue(Notices.list(for: s).isEmpty)
    let rows = PortTable.rows(ports: s.ports, thisInstance: s.instanceId, es5Enabled: s.config.es5Enabled)
    XCTAssertEqual(rows.filter(\.selectable).count, 15)
    XCTAssertEqual(rows.first { !$0.selectable }?.title, "ES-8 out 7 — ES-5 data")
  }

  /// The three panel fixtures share their instance: "Bass" (1), a Voice on the running Clarett, voice 1 claimed.
  private func assertVoiceRunning(_ s: Snapshot, _ name: String) {
    XCTAssertEqual(s.instanceId, 1, name)
    XCTAssertEqual(s.instance.role, "voice", name)
    XCTAssertEqual(s.instance.label, "Bass", name)
    XCTAssertEqual(s.instance.voice.slots[0], VoiceSlot(pitchPort: "es8.out1", gatePort: "es5.gate1",
                                                       table: "VCO-6 green 2026-10-29", tableOutput: "es8.out1"), name)
    XCTAssertEqual(s.bridge.state, .running, name)
    XCTAssertEqual(s.bridge.generation, 1, name)
    XCTAssertEqual(s.ports[0].owner, PortOwner(instanceId: 1, label: "Bass", role: "voice", signal: "pitch1"), name)
    XCTAssertEqual(s.ports[8].owner, PortOwner(instanceId: 1, label: "Bass", role: "voice", signal: "gate1"), name)
    XCTAssertEqual(s.calibrations, ["VCO-6 green 2026-10-29"], name)
    XCTAssertEqual(s.calibration.voice, 1, name)
    XCTAssertEqual(s.calibration.inputs, Fixture.inputDevices, name)
    XCTAssertEqual(s.calibration.holder, CalibrationHolder(instanceId: 1, voice: 1, label: "Bass"), "\(name): this instance holds the run")
  }

  func testDecodesThePlugInsCalibrationResultSnapshot() throws {
    let s = try Fixture.snapshot(Fixture.calibration)
    assertVoiceRunning(s, Fixture.calibration)
    let c = s.calibration
    XCTAssertEqual(c.phase, .result)
    XCTAssertFalse(c.asking)
    XCTAssertNil(c.listen, "the capture stopped at the result")
    XCTAssertEqual(c.sweep, SweepStatus(step: 109, of: 109, volts: 6, hz: 1046.5,
                                        points: [CurvePoint(volts: -3, cents: -20.5), CurvePoint(volts: 1.5, cents: 0.5),
                                                 CurvePoint(volts: 6, cents: 8.25)],
                                        drift: 2))
    XCTAssertEqual(c.result, CalibrationResultStatus(firstNote: 12, lastNote: 120, worstCents: 1.75, driftCents: 2,
                                                     trackedLo: -3, trackedHi: 6,
                                                     absent: [AbsentNoteStatus(note: 116, reason: "octaveJump", volts: 6.92)],
                                                     warnings: ["drift", "clipping"]))
    XCTAssertNil(c.error)
    XCTAssertNil(c.errorDetail)
    XCTAssertEqual(c.library, LibraryTableStatus(name: "VCO-6 green 2026-10-29", imported: false, outputPort: "es8.out1",
                                                 date: "2026-10-29T14:05:09", a4: 442, trackedLo: -3, trackedHi: 6,
                                                 driftCents: 2, worstCents: 1.75, absent: 1, warnings: ["drift"],
                                                 points: [CurvePoint(volts: -3, cents: -20.5), CurvePoint(volts: 6, cents: 8.25)]))
  }

  func testDecodesThePlugInsListeningSnapshot() throws {
    let s = try Fixture.snapshot(Fixture.listen)
    assertVoiceRunning(s, Fixture.listen)
    let c = s.calibration
    XCTAssertEqual(c.phase, .listen)
    XCTAssertTrue(c.asking, "the prompt is up again while the earlier listen meters")
    XCTAssertEqual(c.listen, ListenStatus(uid: "AppleUSBAudioEngine:Focusrite:Clarett 8Pre:1:1", channel: 13, level: 0.25,
                                          peaks: [0.01] + Array(repeating: 0, count: 11) + [0.5] + Array(repeating: 0, count: 7),
                                          hz: 261.6, clarity: 0.97, state: "steady"))
    XCTAssertEqual(c.inputs[0].channels[12], "ADAT 1", "channel 13 is ES-8 in 1 over ADAT")
    XCTAssertNil(c.sweep)
    XCTAssertNil(c.result)
    XCTAssertNil(c.error)
    XCTAssertNil(c.errorDetail)
    XCTAssertNil(c.library)
  }

  func testDecodesThePlugInsCaptureFailedSnapshot() throws {
    let s = try Fixture.snapshot(Fixture.captureFailed)
    assertVoiceRunning(s, Fixture.captureFailed)
    let c = s.calibration
    XCTAssertEqual(c.phase, .idle)
    XCTAssertFalse(c.asking)
    XCTAssertNil(c.listen)
    XCTAssertNil(c.sweep)
    XCTAssertNil(c.result)
    XCTAssertEqual(c.error, "captureFailed")
    XCTAssertEqual(c.errorDetail, "no input device with that UID")
    XCTAssertNil(c.library)
  }

  /// Every key the decoder reads (each struct's `CodingKeys`) is in the plug-in's output, and every key the
  /// plug-in writes is read: a key renamed or dropped on either side fails here.
  func testTheDecoderReadsExactlyThePlugInsKeys() throws {
    for name in Fixture.all {
      let top = try Fixture.object(name)
      assertKeys(top, Snapshot.CodingKeys.self, "\(name)")
      let instance = top["instance"]
      assertKeys(instance, InstanceState.CodingKeys.self, "\(name).instance")
      assertKeys((instance as? [String: Any])?["clock"], ClockSettings.CodingKeys.self, "\(name).instance.clock")
      let voice = (instance as? [String: Any])?["voice"]
      assertKeys(voice, VoiceSettings.CodingKeys.self, "\(name).instance.voice")
      let voiceSlots = try XCTUnwrap((voice as? [String: Any])?["slots"] as? [Any], "\(name).instance.voice.slots")
      XCTAssertEqual(voiceSlots.count, 4)
      for (i, slot) in voiceSlots.enumerated() {
        assertKeys(slot, VoiceSlot.CodingKeys.self, "\(name).instance.voice.slots[\(i)]")
      }
      let cv = (instance as? [String: Any])?["cv"]
      assertKeys(cv, CvSettings.CodingKeys.self, "\(name).instance.cv")
      let cvSlots = try XCTUnwrap((cv as? [String: Any])?["slots"] as? [Any], "\(name).instance.cv.slots")
      XCTAssertEqual(cvSlots.count, 8)
      for (i, slot) in cvSlots.enumerated() {
        assertKeys(slot, CvSlot.CodingKeys.self, "\(name).instance.cv.slots[\(i)]")
      }
      // Schema 4: the routes of every role and the Mixer.
      let mixer = (instance as? [String: Any])?["mixer"]
      assertKeys(mixer, MixerSettings.CodingKeys.self, "\(name).instance.mixer")
      for (path, parent) in [("voice", voice), ("cv", cv), ("mixer", mixer)] {
        let routes = try XCTUnwrap((parent as? [String: Any])?["routes"] as? [Any], "\(name).instance.\(path).routes")
        for (i, r) in routes.enumerated() {
          assertKeys(r, RouteSettings.CodingKeys.self, "\(name).instance.\(path).routes[\(i)]")
        }
        // Schema 5: every role's generators, two LFOs and two envelopes.
        let mod = (parent as? [String: Any])?["mod"]
        assertKeys(mod, ModulatorSettings.CodingKeys.self, "\(name).instance.\(path).mod")
        let lfos = try XCTUnwrap((mod as? [String: Any])?["lfo"] as? [Any], "\(name).instance.\(path).mod.lfo")
        let envs = try XCTUnwrap((mod as? [String: Any])?["env"] as? [Any], "\(name).instance.\(path).mod.env")
        XCTAssertEqual(lfos.count, 2)
        XCTAssertEqual(envs.count, 2)
        for (i, l) in lfos.enumerated() { assertKeys(l, LfoSettings.CodingKeys.self, "\(name).instance.\(path).mod.lfo[\(i)]") }
        for (i, e) in envs.enumerated() { assertKeys(e, EnvSettings.CodingKeys.self, "\(name).instance.\(path).mod.env[\(i)]") }
      }
      try assertInputsKeys(top, name)
      let bridge = top["bridge"]
      assertKeys(bridge, BridgeStatus.CodingKeys.self, "\(name).bridge")
      let eviction = (bridge as? [String: Any])?["lastEviction"]
      if name == Fixture.running {
        assertKeys(eviction, Eviction.CodingKeys.self, "\(name).bridge.lastEviction")
      } else {
        XCTAssertTrue(eviction is NSNull, "\(name).bridge.lastEviction should be null")
      }
      assertKeys(top["config"], StudioConfig.CodingKeys.self, "\(name).config")
      let config = top["config"] as? [String: Any]
      XCTAssertEqual((config?["es8OutScale"] as? [Any])?.count, 8, "\(name).config.es8OutScale")
      XCTAssertEqual((config?["es8OutOffset"] as? [Any])?.count, 8, "\(name).config.es8OutOffset")
      assertKeys(top["producer"], ProducerStatus.CodingKeys.self, "\(name).producer")
      try assertCalibrationKeys(top["calibration"], name)
      if name == Fixture.running {
        assertKeys(top["test"], TestLevel.CodingKeys.self, "\(name).test")
      } else {
        XCTAssertTrue(top["test"] is NSNull, "\(name).test should be null")
      }
      XCTAssertTrue(top["calibrations"] is [Any], "\(name).calibrations is not an array")
      XCTAssertTrue(top["portErrors"] is [String: Any], "\(name).portErrors is not an object")
      XCTAssertTrue(top["devices"] is [Any], "\(name).devices is not an array")
      let ports = try XCTUnwrap(top["ports"] as? [[String: Any]], "\(name).ports")
      XCTAssertEqual(ports.count, 16)
      var owners = 0
      for (i, port) in ports.enumerated() {
        assertKeys(port, PortStatus.CodingKeys.self, "\(name).ports[\(i)]")
        if let owner = port["owner"], !(owner is NSNull) {
          assertKeys(owner, PortOwner.CodingKeys.self, "\(name).ports[\(i)].owner")
          owners += 1
        }
      }
      XCTAssertEqual(owners, name == Fixture.running ? 3 : name == Fixture.noDevice ? 0 : name == Fixture.modulators ? 6 : 2, name)
    }
  }

  /// `calibration` and the objects under it, each where the fixture has one; between them the fixtures have every
  /// object non-null.
  private func assertCalibrationKeys(_ object: Any?, _ name: String) throws {
    assertKeys(object, CalibrationStatus.CodingKeys.self, "\(name).calibration")
    let c = try XCTUnwrap(object as? [String: Any], "\(name).calibration")
    let inputs = try XCTUnwrap(c["inputs"] as? [Any], "\(name).calibration.inputs")
    for (i, input) in inputs.enumerated() {
      assertKeys(input, InputDevice.CodingKeys.self, "\(name).calibration.inputs[\(i)]")
    }
    let objects: [(String, any (CodingKey & CaseIterable).Type)] = [
      ("listen", ListenStatus.CodingKeys.self), ("sweep", SweepStatus.CodingKeys.self),
      ("result", CalibrationResultStatus.CodingKeys.self), ("holder", CalibrationHolder.CodingKeys.self),
      ("library", LibraryTableStatus.CodingKeys.self),
    ]
    for (key, keys) in objects {
      guard let o = c[key], !(o is NSNull) else { continue }
      assertAnyKeys(o, keys, "\(name).calibration.\(key)")
    }
    if let r = c["result"] as? [String: Any], let absent = r["absent"] as? [Any] {
      for (i, a) in absent.enumerated() {
        assertKeys(a, AbsentNoteStatus.CodingKeys.self, "\(name).calibration.result.absent[\(i)]")
      }
    }
  }

  /// `assertKeys` for a key type picked at run time (the calibration's sub-objects in a table).
  private func assertAnyKeys(_ object: Any?, _ keys: any (CodingKey & CaseIterable).Type, _ path: String,
                             file: StaticString = #filePath, line: UInt = #line) {
    func open<K: CodingKey & CaseIterable>(_ k: K.Type) { assertKeys(object, k, path, file: file, line: line) }
    open(keys)
  }

  /// Schema 4: `inputs` with its four meters and trims, `mod`, `trim` and its result, wherever a fixture has one.
  private func assertInputsKeys(_ top: [String: Any], _ name: String) throws {
    assertKeys(top["inputs"], InputsStatus.CodingKeys.self, "\(name).inputs")
    let inputs = try XCTUnwrap(top["inputs"] as? [String: Any], "\(name).inputs")
    let meters = try XCTUnwrap(inputs["meters"] as? [Any], "\(name).inputs.meters")
    XCTAssertEqual(meters.count, 4)
    for (i, m) in meters.enumerated() {
      assertKeys(m, InputMeterStatus.CodingKeys.self, "\(name).inputs.meters[\(i)]")
    }
    let trims = try XCTUnwrap(inputs["trims"] as? [Any], "\(name).inputs.trims")
    XCTAssertEqual(trims.count, 4)
    for (i, t) in trims.enumerated() where !(t is NSNull) {
      assertKeys(t, InputTrimStatus.CodingKeys.self, "\(name).inputs.trims[\(i)]")
    }
    XCTAssertEqual((inputs["channels"] as? [Any])?.count, 4, "\(name).inputs.channels")
    assertKeys(top["mod"], ModStatus.CodingKeys.self, "\(name).mod")
    XCTAssertEqual(((top["mod"] as? [String: Any])?["outputClips"] as? [Any])?.count, 8, "\(name).mod.outputClips")
    assertKeys(top["trim"], TrimRunStatus.CodingKeys.self, "\(name).trim")
    if let r = (top["trim"] as? [String: Any])?["result"], !(r is NSNull) {
      assertKeys(r, TrimResultStatus.CodingKeys.self, "\(name).trim.result")
    }
  }

  func testEverySchema4ObjectIsNonNullInSomeFixture() throws {
    var seen = Set<String>()
    for name in Fixture.all {
      let top = try Fixture.object(name)
      let inputs = try XCTUnwrap(top["inputs"] as? [String: Any])
      for key in ["error", "notice"] where !(inputs[key] is NSNull) { seen.insert("inputs.\(key)") }
      if let trims = inputs["trims"] as? [Any], trims.contains(where: { !($0 is NSNull) }) { seen.insert("inputs.trims") }
      let trim = try XCTUnwrap(top["trim"] as? [String: Any])
      for key in ["input", "reference", "error", "errorDetail", "result"] where !(trim[key] is NSNull) { seen.insert("trim.\(key)") }
      let instance = try XCTUnwrap(top["instance"] as? [String: Any])
      for role in ["voice", "cv", "mixer"] {
        if let r = (instance[role] as? [String: Any])?["routes"] as? [Any], !r.isEmpty { seen.insert("\(role).routes") }
      }
    }
    XCTAssertEqual(seen, ["inputs.error", "inputs.notice", "inputs.trims", "trim.input", "trim.reference", "trim.error",
                          "trim.errorDetail", "trim.result", "voice.routes", "cv.routes", "mixer.routes"])
  }

  func testDecodesTheSchema4Objects() throws {
    let s = try Fixture.snapshot(Fixture.running)
    XCTAssertEqual(s.instance.voice.routes, [
      RouteSettings(id: 3, source: "es8.in2", dest: "pitch", index: 0, mode: "raw", quantize: false, on: false, amount: -0.5,
                    offset: 1.25, slewMs: 40),
      RouteSettings(id: 7, source: "es8.in1", dest: "pitch", index: 1, mode: "calibrated", quantize: true, on: true,
                    amount: 1, offset: 0, slewMs: 0),
      RouteSettings(id: 9, source: "es8.in4", dest: "fine", index: 2, mode: "calibrated", quantize: false, on: true,
                    amount: 2, offset: -12, slewMs: 0),
      RouteSettings(id: 11, source: "env1", dest: "aux", index: 2, mode: "calibrated", quantize: false, on: true,
                    amount: 0.5, offset: 0, slewMs: 0),   // schema 5
    ])
    XCTAssertEqual(s.instance.voice.routes[0].input, 2)
    XCTAssertEqual(s.instance.cv.routes.map(\.id), [1])
    XCTAssertEqual(s.instance.cv.routes[0].offset, 25)
    XCTAssertEqual(s.instance.mixer.outputs, [2, 6])
    XCTAssertEqual(s.instance.mixer.routes.map(\.index), [2])
    let i = s.inputs
    XCTAssertTrue(i.allowed)
    XCTAssertTrue(i.enabled)
    XCTAssertTrue(i.on)
    XCTAssertNil(i.error)
    XCTAssertNil(i.notice)
    XCTAssertEqual(i.lost, 15)
    XCTAssertEqual(i.nonFinite, 16)
    XCTAssertEqual(i.channels, [13, 14, 15, 16])
    XCTAssertEqual(i.meters[0], InputMeterStatus(peak: 2.5, volts: 2.25, clip: false, delivered: true, trimmed: true,
                                                 readers: ["Bass", "Lead é"]))
    XCTAssertTrue(i.meters[1].clip)
    XCTAssertFalse(i.meters[3].delivered)
    XCTAssertEqual(i.trims[0], InputTrimStatus(gain: 10.42, offset: -0.012, reference: "es8.out2", date: "2026-10-30T09:05:00",
                                               checkMv: [0.8, -1.1]))
    XCTAssertNil(i.trims[1])
    XCTAssertEqual(i.trims[2]?.reference, "es8.out5")
    XCTAssertTrue(i.meters[2].trimmed, "its trim is stored")
    XCTAssertEqual(s.mod, ModStatus(routeClips: [], outputClips: [false, false, false, true, false, false, false, false],
                                    dropped: 1))
    XCTAssertEqual(s.trim, TrimRunStatus(input: 1, reference: 2, phase: .result, step: 7, of: 7, volts: 3, error: nil,
                                         errorDetail: nil, atVolts: 0, residualMv: 0,
                                         result: TrimResultStatus(gain: 10.42, offset: -0.012, checkMv: [0.8, -1.1])))
    let d = try Fixture.snapshot(Fixture.routes)
    XCTAssertEqual(d.instance.role, "voice")
    XCTAssertEqual(d.instance.voice.routes.map(\.amount), [0.5])
    XCTAssertFalse(d.inputs.enabled)
    XCTAssertEqual(d.inputs.notice, "Inputs need microphone access")
    XCTAssertNil(d.inputs.error, "the latch is off: no input error")
    XCTAssertEqual(d.inputs.channels, [13, 14, 15, 0])
    XCTAssertEqual(d.trim.phase, .refused)
    XCTAssertEqual(d.trim.error, "checkFailed")
    XCTAssertEqual(d.trim.atVolts, 3)
    XCTAssertEqual(d.trim.residualMv, 7.25)
    XCTAssertNil(d.trim.errorDetail)
    XCTAssertNil(d.trim.result)
    let f = try Fixture.snapshot(Fixture.inputsFailed)
    XCTAssertTrue(f.inputs.enabled)
    XCTAssertFalse(f.inputs.on)
    XCTAssertEqual(f.inputs.error, "ES-8 in 4: input format is not float32")
    XCTAssertEqual(f.trim.phase, .aborted)
    XCTAssertEqual(f.trim.error, "referenceLost")
    XCTAssertEqual(f.trim.errorDetail, "taken by Drums é (cv1)")
    XCTAssertEqual(f.portErrors["reference"], f.trim.errorDetail, "the detail is the reference's port error")
    let r = try Fixture.snapshot(Fixture.calibration)
    XCTAssertEqual(r.mod.routeClips, [5])
    XCTAssertEqual(r.instance.voice.routes.map(\.id), [5])
    XCTAssertTrue(try Fixture.snapshot(Fixture.listen).inputs.asking)
    let n = try Fixture.snapshot(Fixture.noDevice)
    XCTAssertEqual(n.inputs, InputsStatus())
    XCTAssertEqual(n.mod, ModStatus())
    XCTAssertEqual(n.trim, TrimRunStatus())
    XCTAssertEqual(n.instance.mixer, MixerSettings())
  }

  /// A full array keeps each element at its index: a bad element falls back to its own default, never shifts the
  /// others, and a channel too large for an Int is a bad element (no trap).
  func testSchema4ArraysKeepTheirIndices() throws {
    let json = """
    {"schema":6,"inputs":{"channels":[13,1e300,"x",12.7],"meters":[{"peak":1},"bad",{"peak":3},{"peak":4}],
     "trims":[null,{"gain":9},"x",{"gain":11}]},"mod":{"outputClips":[true,"x",true,false,false,false,false,false]}}
    """
    let s = try Snapshot.decode(Data(json.utf8))
    XCTAssertEqual(s.inputs.channels, [13, 14, 15, 12])
    XCTAssertEqual(s.inputs.meters.map(\.peak), [1, 0, 3, 4])
    XCTAssertEqual(s.inputs.trims.map { $0?.gain }, [nil, 9, nil, 11])
    XCTAssertEqual(s.mod.outputClips, [true, false, true, false, false, false, false, false])
  }

  /// A schema-4 snapshot without `inputs`, `mod` or `trim` (or with them null) decodes them to their defaults.
  func testSchema4WithoutItsObjectsDecodesDefaults() throws {
    for json in [#"{"schema":6}"#, #"{"schema":6,"inputs":null,"mod":null,"trim":null}"#] {
      let s = try Snapshot.decode(Data(json.utf8))
      XCTAssertEqual(s.inputs, InputsStatus(), json)
      XCTAssertEqual(s.mod, ModStatus(), json)
      XCTAssertEqual(s.trim, TrimRunStatus(), json)
    }
  }

  /// The schema-4 objects are lenient like the rest.
  func testSchema4IsLenient() throws {
    let json = """
    {"schema":6,"instance":{"voice":{"routes":[{"id":"x","source":3,"amount":"big"},7]},"mixer":{"outputs":[0,3,9,"2"],"routes":{}}},
     "inputs":{"allowed":"no","channels":[13,14],"meters":[{"peak":1}],"trims":"none"},
     "mod":{"routeClips":[1,"2",3],"outputClips":[true]},"trim":{"input":9,"reference":2.5,"phase":"warming","result":3}}
    """
    let s = try Snapshot.decode(Data(json.utf8))
    XCTAssertEqual(s.instance.voice.routes, [RouteSettings()], "a malformed route keeps its defaults; a non-object is skipped")
    XCTAssertEqual(s.instance.voice.routes[0].input, 1)
    XCTAssertEqual(s.instance.mixer.outputs, [3])
    XCTAssertEqual(s.instance.mixer.routes, [])
    XCTAssertTrue(s.inputs.allowed)
    XCTAssertEqual(s.inputs.channels, [13, 14, 15, 16], "a short array keeps the defaults")
    XCTAssertEqual(s.inputs.meters, InputsStatus().meters)
    XCTAssertEqual(s.inputs.trims, InputsStatus().trims)
    XCTAssertEqual(s.mod.routeClips, [1, 3])
    XCTAssertEqual(s.mod.outputClips, ModStatus().outputClips)
    XCTAssertNil(s.trim.input)
    XCTAssertNil(s.trim.reference)
    XCTAssertEqual(s.trim.phase, .unknown)
    XCTAssertNil(s.trim.result)
  }

  /// Schema 5 (M5): the generators of every role, the Aux ports, the generator sources and the live values.
  func testDecodesTheSchema5Objects() throws {
    let m = try Fixture.snapshot(Fixture.modulators)
    let v = m.instance.voice
    XCTAssertEqual(v.slots.map(\.auxPort), ["es8.out3", "es8.out4", nil, nil])
    XCTAssertEqual(m.instance.port(for: "aux2"), "es8.out4")
    XCTAssertNil(m.instance.port(for: "aux5"))
    XCTAssertEqual(v.mod.lfo[0], LfoSettings(shape: "triangle", rateMode: "sync", rateHz: 1, division: "1/8",
                                             divisionKind: "dotted", phase: 0, polarity: "bipolar", width: 50,
                                             resetOnTransport: false, resetOnNote: false))
    XCTAssertEqual(v.mod.lfo[1].shape, "smoothRandom")
    XCTAssertEqual(v.mod.lfo[1].polarity, "unipolar")
    XCTAssertEqual(v.mod.lfo[1].phase, 180)
    XCTAssertEqual(v.mod.env[0], EnvSettings(trigger: "gate", attackMs: 2, decayMs: 450, releaseMs: 1200, sustain: 60,
                                             curve: 0.75, input: 1, thresholdV: 1, division: "1/4", divisionKind: "straight",
                                             resetOnTransport: false))
    XCTAssertEqual(v.mod.env[1].trigger, "input")
    XCTAssertEqual(v.mod.env[1].input, 2)
    XCTAssertEqual(v.mod.env[1].thresholdV, 2.5)
    XCTAssertEqual(v.routes.map(\.source), ["lfo1", "lfo2", "env1", "env2", "es8.in1", "env1", "es8.in2", "lfo1"])
    XCTAssertEqual(v.routes.filter { $0.dest == "aux" }.map(\.index), [0, 2, 1])
    XCTAssertEqual(v.routes[4].input, 1)
    XCTAssertEqual(v.routes[0].input, 0, "a generator source is no input")
    XCTAssertEqual(m.mod.values, [-2.5, 7.25, 6, 9.25])
    XCTAssertEqual(m.mod.routeClips, [8])
    // In 1 read by route 5, in 2 by Env 2 (Input): both name "Lead", as the plug-in's readers list does.
    XCTAssertEqual(m.inputs.meters.prefix(2).map(\.readers), [["Lead"], ["Lead"]])
    XCTAssertEqual(m.inputs.meters.prefix(2).map(\.delivered), [true, true])
    XCTAssertEqual(try Fixture.snapshot(Fixture.calibration).mod.values, [2.5, 2.5, 6.25, 6.25], "a running Voice has a bank")
    let r = try Fixture.snapshot(Fixture.running)
    XCTAssertNil(r.mod.values, "the Clock role has no bank")
    XCTAssertEqual(r.instance.voice.slots[1].auxPort, "es8.out6")
    XCTAssertEqual(r.instance.voice.mod.lfo[0], LfoSettings(shape: "square", rateMode: "sync", rateHz: 2.5, division: "1/8",
                                                            divisionKind: "dotted", phase: 90, polarity: "unipolar",
                                                            width: 25, resetOnTransport: true, resetOnNote: true))
    XCTAssertEqual(r.instance.voice.mod.env[0].releaseMs, 800)
    XCTAssertEqual(r.instance.cv.mod.env[1], EnvSettings(trigger: "input", attackMs: 1, decayMs: 2000, releaseMs: 50,
                                                         sustain: 100, curve: -1, input: 3, thresholdV: -2.5,
                                                         division: "2bars", divisionKind: "triplet", resetOnTransport: false))
    XCTAssertEqual(r.instance.cv.mod.lfo, ModulatorSettings().lfo)
    XCTAssertEqual(r.instance.mixer.mod.lfo[1].shape, "smoothRandom")
    XCTAssertEqual(r.instance.mixer.mod.lfo[1].rateHz, 0.05)
    XCTAssertEqual(r.instance.mixer.mod.env[0].trigger, "grid")
    XCTAssertEqual(r.instance.mixer.mod.env[0].division, "4bars")
    XCTAssertTrue(r.instance.mixer.mod.env[0].resetOnTransport)
    XCTAssertEqual(r.instance.mixer.routes[0].source, "env2")
    XCTAssertEqual(r.instance.voice.routes.last, RouteSettings(id: 11, source: "env1", dest: "aux", index: 2, mode: "calibrated",
                                                               quantize: false, on: true, amount: 0.5, offset: 0, slewMs: 0))
    let n = try Fixture.snapshot(Fixture.noDevice)
    XCTAssertEqual(n.instance.voice.mod, ModulatorSettings())
    XCTAssertEqual(n.instance.voice.slots.map(\.auxPort), [nil, nil, nil, nil])
  }

  /// The schema-5 objects are lenient: a missing `mod` is the defaults, short arrays are padded, a bad element keeps its
  /// index's defaults, wrong-typed fields keep theirs, and `values` is four numbers or nothing.
  func testSchema5IsLenient() throws {
    let json = """
    {"schema":6,"instance":{"voice":{"mod":{"lfo":[{"shape":3,"rateHz":"fast","width":20,"resetOnNote":"yes"}],
     "env":["x",{"trigger":"grid","input":9,"sustain":null}]},"slots":[{"auxPort":5}]},"cv":{"mod":null},"mixer":{"mod":[]}},
     "mod":{"values":[1,2,"x",4]}}
    """
    let s = try Snapshot.decode(Data(json.utf8))
    let m = s.instance.voice.mod
    XCTAssertEqual(m.lfo.count, 2)
    XCTAssertEqual(m.lfo[0].shape, "sine")
    XCTAssertEqual(m.lfo[0].rateHz, 1)
    XCTAssertEqual(m.lfo[0].width, 20)
    XCTAssertFalse(m.lfo[0].resetOnNote)
    XCTAssertEqual(m.lfo[1], LfoSettings())
    XCTAssertEqual(m.env[0], EnvSettings())
    XCTAssertEqual(m.env[1].trigger, "grid")
    XCTAssertEqual(m.env[1].input, 1, "an input outside 1-4 reads 1, as normaliseEnv")
    XCTAssertEqual(m.env[1].sustain, 70)
    XCTAssertNil(s.instance.voice.slots[0].auxPort)
    XCTAssertEqual(s.instance.cv.mod, ModulatorSettings())
    XCTAssertEqual(s.instance.mixer.mod, ModulatorSettings())
    XCTAssertNil(s.mod.values, "a value that is not a number shows none")
    XCTAssertNil(try Snapshot.decode(Data(#"{"schema":6,"mod":{"values":[1,2,3]}}"#.utf8)).mod.values)
    XCTAssertEqual(try Snapshot.decode(Data(#"{"schema":6,"mod":{"values":[1,2,3,4,5]}}"#.utf8)).mod.values, [1, 2, 3, 4])
  }

  /// Schema 6 (M6): where the generators are and what each output carries.
  func testDecodesTheSchema6Objects() throws {
    let m = try Fixture.snapshot(Fixture.modulators)
    XCTAssertEqual(m.mod.phases, [0.875, 0.375, 0.5, 0.25])
    XCTAssertEqual(m.mod.stages, ["sustain", "decay"])
    XCTAssertEqual(m.mod.rates, [2, 8], "cycles per second (Codex plan round 1 #6)")
    XCTAssertEqual(m.mod.seq, 4242, "the publication's identity (Codex plan round 2 #5)")
    XCTAssertEqual(m.mod.outputVolts, [0.5, -1.25, 3, 4.625, 0, 2.5, nil, 0])
    let c = try Fixture.snapshot(Fixture.calibration)
    XCTAssertEqual(c.mod.stages, ["attack", "attack"])
    XCTAssertEqual(c.mod.rates, [1, 1])
    XCTAssertEqual(c.mod.outputVolts[0], -0.75)
    XCTAssertNil(c.mod.outputVolts[1], "not mapped")
    let r = try Fixture.snapshot(Fixture.running)
    XCTAssertNil(r.mod.phases, "the Clock role has no bank: no positions, as no values")
    XCTAssertNil(r.mod.stages)
    XCTAssertNil(r.mod.rates)
    XCTAssertNil(r.mod.seq)
    XCTAssertEqual(r.mod.outputVolts, Array(repeating: nil, count: 8))
  }

  /// Schema 6 is lenient: phases are four numbers or nothing, stages two names or nothing (an unknown one reads idle),
  /// output volts keep their indices (a non-number is no volts) and are cut or padded to 8.
  func testSchema6IsLenient() throws {
    let json = #"{"schema":6,"mod":{"phases":[0.1,0.2,"x",0.4],"stages":["decay","wobble"],"rates":[1],"outputVolts":[1,"x",null,2.5]}}"#
    let s = try Snapshot.decode(Data(json.utf8))
    XCTAssertNil(s.mod.phases)
    XCTAssertNil(s.mod.rates, "two numbers or nothing")
    XCTAssertEqual(s.mod.stages, ["decay", "idle"])
    XCTAssertEqual(s.mod.outputVolts, [1, nil, nil, 2.5, nil, nil, nil, nil])
    let t = try Snapshot.decode(Data(#"{"schema":6,"mod":{"phases":[0,0.5,1,0.25,9],"stages":["release"],"outputVolts":7}}"#.utf8))
    XCTAssertEqual(t.mod.phases, [0, 0.5, 1, 0.25])
    XCTAssertNil(t.mod.stages)
    XCTAssertNil(t.mod.rates, "absent")
    XCTAssertNil(t.mod.seq)
    XCTAssertNil(try Snapshot.decode(Data(#"{"schema":6,"mod":{"seq":"x"}}"#.utf8)).mod.seq, "a number or nothing")
    XCTAssertEqual(t.mod.outputVolts, Array(repeating: nil, count: 8))
  }

  func testEveryCalibrationObjectIsNonNullInSomeFixture() throws {
    var seen = Set<String>()
    for name in Fixture.all {
      let c = try XCTUnwrap(try Fixture.object(name)["calibration"] as? [String: Any])
      for key in ["listen", "sweep", "result", "holder", "library", "error", "errorDetail"] where !(c[key] is NSNull) {
        seen.insert(key)
      }
      if c["asking"] as? Bool == true { seen.insert("asking") }
    }
    XCTAssertEqual(seen, ["listen", "sweep", "result", "holder", "library", "error", "errorDetail", "asking"])
  }

  private func assertKeys<K: CodingKey & CaseIterable>(_ object: Any?, _ keys: K.Type, _ path: String,
                                                       file: StaticString = #filePath, line: UInt = #line) {
    guard let o = object as? [String: Any] else {
      XCTFail("\(path) is not an object in the plug-in's snapshot", file: file, line: line)
      return
    }
    let read = Set(K.allCases.map(\.stringValue))
    let written = Set(o.keys)
    XCTAssertEqual(read.subtracting(written).sorted(), [],
                   "\(path): keys the Swift decoder reads that the plug-in does not write", file: file, line: line)
    XCTAssertEqual(written.subtracting(read).sorted(), [],
                   "\(path): keys the plug-in writes that the Swift decoder does not read", file: file, line: line)
  }

  func testMissingOptionalKeysFallBackToThePlugInDefaults() throws {
    let s = try Snapshot.decode(Data(#"{"schema":6,"instanceId":3}"#.utf8))
    XCTAssertEqual(s.instanceId, 3)
    XCTAssertEqual(s.instance, InstanceState())
    XCTAssertTrue(s.instance.labelFollowsTrack)
    XCTAssertEqual(s.instance.label, "Clock")
    XCTAssertEqual(s.bridge.state, .unknown)
    XCTAssertEqual(s.config, StudioConfig(deviceName: "Clarett", es5Enabled: true, trimMs: 0))
    XCTAssertTrue(s.ports.isEmpty)
    XCTAssertTrue(s.devices.isEmpty)
    XCTAssertNil(s.commandError)
    XCTAssertEqual(s.hostBlockSize, 0)
    XCTAssertEqual(s.instance.voice, VoiceSettings())
    XCTAssertEqual(s.instance.voice.slots.count, 4)
    XCTAssertEqual(s.instance.cv.slots.count, 8)
    XCTAssertEqual(s.config.es8OutScale, Array(repeating: 1, count: 8))
    XCTAssertEqual(s.config.es8OutOffset, Array(repeating: 0, count: 8))
    XCTAssertEqual(s.producer, ProducerStatus())
    XCTAssertNil(s.test)
    XCTAssertTrue(s.calibrations.isEmpty)
    XCTAssertFalse(s.bridge.clockActive)
    XCTAssertEqual(s.calibration, CalibrationStatus())
  }

  func testWrongTypedAndUnknownKeysAreTolerated() throws {
    let json = """
    {"schema":6,"instanceId":"seven","future":{"x":1},"hostSampleRate":48000,"hostBlockSize":256.0,
     "commandError":"setPort: unknown port \\"es9.out1\\"",
     "instance":{"label":42,"labelFollowsTrack":"yes","clock":{"clockPort":"es8.out2","runPort":7}},
     "portErrors":{"clock":"taken by X (clock)","run":3},
     "bridge":{"state":"warming","late":"many","sampleRate":48000,"lastEviction":"none","restartRequested":true,"rewinds":2,"registryRevision":"many"},
     "config":{"es5Enabled":false},
     "ports":[{"id":"es5.gate2","owner":{"instanceId":4.0,"label":"Hats"}}, 17, {"id":"es8.out3","reserved":"x"}],
     "devices":["A", 5, "B"]}
    """
    let s = try Snapshot.decode(Data(json.utf8))
    XCTAssertEqual(s.instanceId, 0)
    XCTAssertEqual(s.hostSampleRate, 48000)
    XCTAssertEqual(s.hostBlockSize, 256)
    XCTAssertEqual(s.commandError, "setPort: unknown port \"es9.out1\"")
    XCTAssertEqual(s.instance.label, "Clock")
    XCTAssertTrue(s.instance.labelFollowsTrack)
    XCTAssertEqual(s.instance.clock.clockPort, "es8.out2")
    XCTAssertNil(s.instance.clock.runPort)
    XCTAssertEqual(s.portErrors, ["clock": "taken by X (clock)"])
    XCTAssertEqual(s.bridge.state, .unknown)
    XCTAssertEqual(s.bridge.late, 0)
    XCTAssertEqual(s.bridge.sampleRate, 48000)
    XCTAssertNil(s.bridge.lastEviction)
    XCTAssertTrue(s.bridge.restartRequested)
    XCTAssertEqual(s.bridge.rewinds, 2)
    XCTAssertEqual(s.bridge.registryRevision, 0)
    XCTAssertFalse(s.config.es5Enabled)
    XCTAssertEqual(s.config.deviceName, "Clarett")
    XCTAssertEqual(s.ports.map(\.id), ["es5.gate2", "es8.out3"])
    XCTAssertEqual(s.ports[0].owner?.instanceId, 4)
    XCTAssertEqual(s.ports[0].owner?.label, "Hats")
    XCTAssertEqual(s.ports[1].reserved, "x")
    XCTAssertEqual(s.devices, ["A", "B"])
  }

  func testSchemaIsChecked() {
    XCTAssertThrowsError(try Snapshot.decode(Data(#"{"schema":7,"instanceId":1}"#.utf8))) {
      XCTAssertEqual($0 as? SnapshotError, .unsupportedSchema(7))
    }
    // An M5 plug-in's snapshot is refused, not half read (it has no generator positions or output volts).
    XCTAssertThrowsError(try Snapshot.decode(Data(#"{"schema":5,"instanceId":1}"#.utf8))) {
      XCTAssertEqual($0 as? SnapshotError, .unsupportedSchema(5))
    }
    // An M4 plug-in's snapshot is refused, not half read (it has no generators, Aux ports or live values).
    XCTAssertThrowsError(try Snapshot.decode(Data(#"{"schema":4,"instanceId":1}"#.utf8))) {
      XCTAssertEqual($0 as? SnapshotError, .unsupportedSchema(4))
    }
    // An M3 plug-in's snapshot is refused, not half read (it has no inputs, routes or trim run).
    XCTAssertThrowsError(try Snapshot.decode(Data(#"{"schema":3,"instanceId":1}"#.utf8))) {
      XCTAssertEqual($0 as? SnapshotError, .unsupportedSchema(3))
    }
    // An M2 plug-in's snapshot is refused, not half read (it has no calibration object).
    XCTAssertThrowsError(try Snapshot.decode(Data(#"{"schema":2,"instanceId":1}"#.utf8))) {
      XCTAssertEqual($0 as? SnapshotError, .unsupportedSchema(2))
    }
    // An M1 plug-in's snapshot is refused, not half read.
    XCTAssertThrowsError(try Snapshot.decode(Data(#"{"schema":1,"instanceId":1}"#.utf8))) {
      XCTAssertEqual($0 as? SnapshotError, .unsupportedSchema(1))
    }
    XCTAssertThrowsError(try Snapshot.decode(Data(#"{"instanceId":1}"#.utf8))) {
      XCTAssertEqual($0 as? SnapshotError, .missingSchema)
    }
    XCTAssertThrowsError(try Snapshot.decode(Data(#"{"schema":"1"}"#.utf8))) {
      XCTAssertEqual($0 as? SnapshotError, .unsupportedSchema(-1))
    }
    // A fractional schema is not truncated to 5.
    for bad in [#"{"schema":6.9}"#, #"{"schema":6.5,"instanceId":1}"#, #"{"schema":4.9}"#, #"{"schema":null}"#] {
      XCTAssertThrowsError(try Snapshot.decode(Data(bad.utf8)), bad) {
        XCTAssertEqual($0 as? SnapshotError, .unsupportedSchema(-1), bad)
      }
    }
    XCTAssertEqual(try Snapshot.decode(Data(#"{"schema":6}"#.utf8)).schema, 6)
    XCTAssertThrowsError(try Snapshot.decode(Data("not json".utf8))) {
      XCTAssertEqual($0 as? SnapshotError, .notJSON)
    }
    XCTAssertThrowsError(try Snapshot.decode(Data("[1,2]".utf8))) {
      XCTAssertEqual($0 as? SnapshotError, .notAnObject)
    }
    XCTAssertEqual(SnapshotError.unsupportedSchema(7).description,
                   "the plug-in sent snapshot schema 7; this editor reads schema 6")
  }

  /// Short, long and wrong-typed arrays: the slots are padded or cut to 4 / 8, a non-object slot is the default at its index, a
  /// short trim array keeps the identity, a wrong-typed trim element keeps its index's default.
  func testSchema2ArraysAreFitted() throws {
    let json = """
    {"schema":6,
     "instance":{"voice":{"voices":2.0,"slots":[{"pitchPort":"es8.out1","table":7},"x",{"gatePort":"es5.gate1"}]},
                 "cv":{"slots":[{"port":"es8.out2","range":"pm5","slewMs":"slow"},1,{"port":"es8.out3"},3,4,5,6,7,{"port":"es8.out4"},{}]}},
     "config":{"es8OutScale":[1.01,1.02],"es8OutOffset":[0.01,"x",0.02,0,0,0,0,0,0.5]},
     "producer":{"overflow":4.0,"activeVoices":"two"},
     "test":{"out":2,"volts":-1.5},
     "calibrations":["A",3,"B"]}
    """
    let s = try Snapshot.decode(Data(json.utf8))
    let v = s.instance.voice
    XCTAssertEqual(v.voices, 2)
    XCTAssertEqual(v.slots, [VoiceSlot(pitchPort: "es8.out1", gatePort: nil, table: ""), VoiceSlot(),
                             VoiceSlot(pitchPort: nil, gatePort: "es5.gate1", table: ""), VoiceSlot()],
                   "a non-object slot keeps its index as the default")
    let cv = s.instance.cv.slots
    XCTAssertEqual(cv.count, 8)
    XCTAssertEqual(cv[0], CvSlot(port: "es8.out2", range: "pm5", slewMs: 5))
    XCTAssertEqual(cv[1], CvSlot(), "a number keeps its index as the default")
    XCTAssertEqual(cv[2], CvSlot(port: "es8.out3", range: "0to5", slewMs: 5), "a slot stays at its own index")
    XCTAssertEqual(cv[7], CvSlot(), "a number at the last index is the default; the elements past 8 are cut")
    XCTAssertEqual(s.config.es8OutScale, Array(repeating: 1, count: 8), "a short array keeps the identity")
    XCTAssertEqual(s.config.es8OutOffset, [0.01, 0, 0.02, 0, 0, 0, 0, 0])
    XCTAssertEqual(s.producer, ProducerStatus(overflow: 4, activeVoices: 0, settingsPushFailures: 0))
    XCTAssertEqual(s.test, TestLevel(out: 2, volts: -1.5, pending: false), "a missing pending reads false")
    XCTAssertEqual(s.calibrations, ["A", "B"])
  }

  func testVoicesAreClamped() throws {
    for (raw, want) in [("0", 1), ("9", 4), ("-3", 1), ("2", 2), ("4.0", 4)] {
      let s = try Snapshot.decode(Data(#"{"schema":6,"instance":{"voice":{"voices":\#(raw)}}}"#.utf8))
      XCTAssertEqual(s.instance.voice.voices, want, raw)
    }
  }

  func testPendingTestLevelDecodes() throws {
    let s = try Snapshot.decode(Data(#"{"schema":6,"test":{"out":1,"volts":2.5,"pending":true}}"#.utf8))
    XCTAssertEqual(s.test, TestLevel(out: 1, volts: 2.5, pending: true))
  }

  func testPortForSignal() throws {
    let i = try Fixture.snapshot(Fixture.running).instance
    XCTAssertEqual(i.port(for: "clock"), "es5.gate1")
    XCTAssertEqual(i.port(for: "run"), "es5.gate2")
    XCTAssertEqual(i.port(for: "reset"), "es8.out7")
    XCTAssertEqual(i.port(for: "pitch1"), "es8.out3")
    XCTAssertEqual(i.port(for: "pitch2"), "es8.out2")
    XCTAssertEqual(i.port(for: "gate2"), "es5.gate2")
    XCTAssertNil(i.port(for: "gate1"))
    XCTAssertNil(i.port(for: "pitch4"))
    XCTAssertEqual(i.port(for: "velocity"), "es8.out5")
    XCTAssertNil(i.port(for: "mod"))
    XCTAssertEqual(i.port(for: "cv8"), "es8.out8")
    XCTAssertNil(i.port(for: "cv1"))
    for bad in ["", "pitch0", "pitch5", "gate", "cv9", "cv0", "cv08", "cv+1", "Clock", "test", "velocity1"] {
      XCTAssertNil(i.port(for: bad), bad)
    }
  }

  func testEncodingRoundTrips() throws {
    for name in Fixture.all {
      let s = try Fixture.snapshot(name)
      let again = try Snapshot.decode(try JSONEncoder().encode(s))
      XCTAssertEqual(again, s, name)
    }
  }

  /// The calibration object is lenient like the rest: a bad voice, an unknown phase, a malformed curve point, a
  /// wrong-typed sub-object fall back without failing the snapshot.
  func testCalibrationIsLenient() throws {
    let json = """
    {"schema":6,"calibration":{"voice":7,"phase":"warming","asking":"yes","inputs":[{"device":"A","uid":"a","channels":["In 1",2]},3],
     "listen":{"uid":"a","channel":0,"peaks":[0.5,"x",-1]},"sweep":{"points":[[1,2],[3],"x",[4,5],[6,"y"]]},
     "result":"none","error":5,"holder":{"instanceId":3.0,"voice":2,"label":"Bass"},"library":{"name":"T","points":[[0,1]]}}}
    """
    let c = try Snapshot.decode(Data(json.utf8)).calibration
    XCTAssertNil(c.voice, "voice 7 is out of 1...4")
    XCTAssertEqual(c.phase, .unknown)
    XCTAssertFalse(c.asking)
    XCTAssertEqual(c.inputs, [InputDevice(device: "A", uid: "a", channels: ["In 1"])])
    XCTAssertEqual(c.listen?.channel, 1, "a channel below 1 reads 1")
    XCTAssertEqual(c.listen?.peaks, [0.5, -1, -1], "a non-number peak is not metered")
    XCTAssertEqual(c.sweep?.points, [CurvePoint(volts: 1, cents: 2), CurvePoint(volts: 4, cents: 5)])
    XCTAssertNil(c.result)
    XCTAssertNil(c.error)
    XCTAssertEqual(c.holder, CalibrationHolder(instanceId: 3, voice: 2, label: "Bass"))
    XCTAssertEqual(c.library?.imported, true, "a missing imported reads true")
    XCTAssertEqual(c.library?.points, [CurvePoint(volts: 0, cents: 1)])
    XCTAssertEqual(try Snapshot.decode(Data(#"{"schema":6,"calibration":"x"}"#.utf8)).calibration, CalibrationStatus())
  }
}
