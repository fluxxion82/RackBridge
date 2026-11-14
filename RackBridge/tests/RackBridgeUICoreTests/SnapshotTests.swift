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
  /// Schema 7: topology A (an ES-3 claim, a generic interface offline on dev2) and a foreign engine held after a dropout.
  static let studioA = "snapshot-studio-a"
  static let foreign = "snapshot-foreign"
  /// T16-4: a config.json whose studio the reader refused (its keys as written, the recovery draft).
  static let studioRefused = "snapshot-studio-refused"
  static let all = [running, noDevice, calibration, listen, captureFailed, routes, inputsFailed, modulators, studioA, foreign,
                    studioRefused]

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

extension Snapshot {
  /// Schema 7: the migrated studio of the no-device fixture (the Clarett, the ES-8 over ADAT on outs 11-18 and ins 13-16,
  /// the ES-5 on es8 pair 4: ES-8 out 7 reserved for its data) with its device, ports and input ports, for the models'
  /// tests that build a snapshot by hand. `channels`: the four inputs' device channels (0: not mapped).
  mutating func useMigratedStudio(channels: [Int] = [13, 14, 15, 16]) {
    let n = try! Fixture.snapshot(Fixture.noDevice)
    studio = n.studio
    instanceDevice = n.instanceDevice
    liveDevice = n.liveDevice
    inputs.ports = n.inputs.ports.enumerated().map { i, p in
      var q = p
      q.channel = i < channels.count ? channels[i] : 0
      return q
    }
    for (i, p) in studio.ports.enumerated() where p.kind == StudioPort.input {
      guard let k = Int(p.name.dropFirst("es8.in".count)), k >= 1, k <= channels.count else { continue }
      studio.ports[i].channel = channels[k - 1]
      studio.ports[i].available = channels[k - 1] >= 1
      studio.ports[i].reserved = channels[k - 1] >= 1 ? nil : "not mapped"
    }
  }
}

final class SnapshotTests: XCTestCase {
  func testDecodesThePlugInsRunningSnapshot() throws {
    let s = try Fixture.snapshot(Fixture.running)
    XCTAssertEqual(s.schema, 7)
    XCTAssertEqual(s.instanceId, 7)
    XCTAssertEqual(s.hostSampleRate, 48000)
    XCTAssertEqual(s.hostBlockSize, 512)
    XCTAssertEqual(s.lastBlockFrames, 256)
    XCTAssertEqual(s.lastCycleOffset, 256)
    XCTAssertEqual(s.stateLoads, 0)
    XCTAssertEqual(try Fixture.snapshot(Fixture.modulators).stateLoads, 2, "M6: the state-load count")
    XCTAssertEqual(try Fixture.snapshot(Fixture.modulators).restoreSerial, 7, "M6: the last restore's serial")
    XCTAssertEqual(try Snapshot.decode(Data(#"{"schema":7}"#.utf8)).restoreSerial, 0, "optional: missing reads 0")
    XCTAssertEqual(try Snapshot.decode(Data(#"{"schema":7}"#.utf8)).stateLoads, 0, "optional: missing reads 0 (no schema bump)")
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
    XCTAssertEqual(s.config, StudioConfig(trimMs: -0.4, outputTrims: ["es8.out2": OutputTrim(scale: 1.02, offset: -0.001)],
                                          deviceTrimMs: [:]))
    XCTAssertEqual(s.config.outputTrim("es8.out1"), .identity, "absent: the identity")
    // Schema 7: the studio, its ports by name (the migrated studio's labels are v0.1's texts), the devices.
    let ports = s.studio.ports
    XCTAssertEqual(ports.map(\.name), (1...8).map { "es8.out\($0)" } + (1...8).map { "es5.gate\($0)" } + (1...4).map { "es8.in\($0)" })
    XCTAssertEqual(ports.map(\.label), (1...8).map { "ES-8 out \($0)" } + (1...8).map { "ES-5 gate \($0)" } + (1...4).map { "ES-8 in \($0)" })
    XCTAssertEqual(ports[0], StudioPort(name: "es8.out1", label: "ES-8 out 1", kind: "level", module: "es8", device: "dev1", channel: 11,
                                        voltsFs: 10, verified: true, available: true, reserved: nil,
                                        owner: PortOwner(instanceId: 2, label: "Drums é", role: "clock", signal: "clock")))
    XCTAssertEqual(ports[6].reserved, "ES-5 data")
    XCTAssertEqual(ports[8].owner, PortOwner(instanceId: 7, label: "Clock A", role: "clock", signal: "clock"))
    XCTAssertEqual(ports[8].kind, "gate")
    XCTAssertNil(ports[8].voltsFs, "a gate has no volts at full scale")
    XCTAssertEqual(ports[8].channel, 0)
    XCTAssertEqual(ports[9].owner?.signal, "run")
    XCTAssertEqual(ports[16].kind, "input")
    XCTAssertEqual(ports[16].channel, 13)
    XCTAssertEqual(ports.filter { $0.owner == nil && $0.reserved == nil }.count, 16)
    XCTAssertEqual(s.studio.devices, [StudioDeviceStatus(id: "dev1", uid: "", name: "Clarett", status: "running", error: "")])
    XCTAssertTrue(s.studio.unresolved.isEmpty)
    XCTAssertNil(s.studio.recovery)
    XCTAssertNil(s.studio.refused)
    XCTAssertNil(s.studio.check)
    XCTAssertTrue(s.studio.json.hasPrefix(#"{"devices":[{"id":"dev1","name":"Clarett","uid":""}],"liveDevice":"#), s.studio.json)
    XCTAssertEqual(s.instanceDevice, "dev1")
    XCTAssertEqual(s.liveDevice, LiveDeviceRef(uid: "", name: "Clarett", channel: 1))
    XCTAssertEqual(s.devices.map(\.name), ["Clarett 8Pre", "MacBook Pro Speakers"])
    XCTAssertEqual(s.devices[0], DetectedDeviceStatus(uid: "AppleUSBAudioEngine:Focusrite:Clarett 8Pre:1:1", name: "Clarett 8Pre",
                                                      outputs: 26, inputs: 20, rate: 48000))
    XCTAssertEqual(b.liveDevice, "Clarett 8Pre")
    XCTAssertFalse(b.foreign)
    XCTAssertEqual(s.timeline, TimelineStatus(filter: TimelineStatus.Filter()), "not foreign: the defaults")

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
    XCTAssertEqual(s.test, TestLevel(port: "es8.out3", volts: 5.0, pending: false))
    XCTAssertEqual(s.test?.port, "es8.out3")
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
    let rows = PortTable.rows(ports: s.studio.ports, thisInstance: s.instanceId, device: s.instanceDevice, signal: "reset")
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
    XCTAssertEqual(s.bridge.liveDevice, "Clarett", "as configured: nothing resolved")
    XCTAssertEqual(s.bridge.clocks, 0)
    XCTAssertFalse(s.bridge.clockActive)
    XCTAssertEqual(s.producer, ProducerStatus())
    XCTAssertNil(s.test)
    XCTAssertTrue(s.calibrations.isEmpty)
    XCTAssertTrue(s.devices.isEmpty)
    XCTAssertEqual(s.studio.ports.count, 20)
    XCTAssertTrue(s.studio.ports.allSatisfy { $0.owner == nil })
    XCTAssertEqual(s.studio.ports.compactMap(\.reserved), ["ES-5 data"])
    XCTAssertEqual(s.studio.devices.map(\.status), ["stopped"])
    XCTAssertEqual(s.calibration, CalibrationStatus(), "the panel closed, nothing held, nothing selected")

    XCTAssertEqual(StatusText.statusLine(s.bridge), "Stopped · Clarett")
    XCTAssertEqual(StatusText.blockLine(s), "Live block 512 · device buffer – · last block – · offset 0")
    XCTAssertEqual(Notices.list(for: s).map(\.id), ["stopped"], "phase E: a stopped bridge is the rack's problem")
    let rows = PortTable.rows(ports: s.studio.ports, thisInstance: s.instanceId, device: s.instanceDevice)
    XCTAssertEqual(rows.filter(\.selectable).count, 15)
    XCTAssertEqual(rows.first { !$0.selectable }?.title, "ES-8 out 7 · ±10 V — ES-5 data")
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
    XCTAssertEqual(s.studio.ports[0].owner, PortOwner(instanceId: 1, label: "Bass", role: "voice", signal: "pitch1"), name)
    XCTAssertEqual(s.studio.ports[8].owner, PortOwner(instanceId: 1, label: "Bass", role: "voice", signal: "gate1"), name)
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
      let cutRecord = (bridge as? [String: Any])?["cutRecord"]   // Task 15c
      assertKeys(cutRecord, BridgeStatus.CutRecord.CodingKeys.self, "\(name).bridge.cutRecord")
      assertKeys((cutRecord as? [String: Any])?["failingBy"], BridgeStatus.CutRecord.FailingBy.CodingKeys.self,
                 "\(name).bridge.cutRecord.failingBy")
      let restarts = try XCTUnwrap((bridge as? [String: Any])?["restarts"] as? [Any], "\(name).bridge.restarts")   // GD-3
      XCTAssertEqual(restarts.isEmpty, name != Fixture.foreign, "\(name): restarts only in the foreign fixture")
      for (i, r) in restarts.enumerated() { assertKeys(r, RestartAttempt.CodingKeys.self, "\(name).bridge.restarts[\(i)]") }
      let eviction = (bridge as? [String: Any])?["lastEviction"]
      if name == Fixture.running {
        assertKeys(eviction, Eviction.CodingKeys.self, "\(name).bridge.lastEviction")
      } else {
        XCTAssertTrue(eviction is NSNull, "\(name).bridge.lastEviction should be null")
      }
      assertKeys(top["config"], StudioConfig.CodingKeys.self, "\(name).config")
      let config = top["config"] as? [String: Any]
      for (port, trim) in (config?["outputTrims"] as? [String: Any]) ?? [:] {
        assertKeys(trim, OutputTrim.CodingKeys.self, "\(name).config.outputTrims.\(port)")
      }
      XCTAssertTrue(config?["deviceTrimMs"] is [String: Any], "\(name).config.deviceTrimMs is not an object")
      XCTAssertTrue(config?["deviceBufferFrames"] is [String: Any], "\(name).config.deviceBufferFrames is not an object")
      try assertStudioKeys(top, name)
      assertKeys(top["producer"], ProducerStatus.CodingKeys.self, "\(name).producer")
      try assertCalibrationKeys(top["calibration"], name)
      if name == Fixture.running {
        assertKeys(top["test"], TestLevel.CodingKeys.self, "\(name).test")
      } else {
        XCTAssertTrue(top["test"] is NSNull, "\(name).test should be null")
      }
      XCTAssertTrue(top["calibrations"] is [Any], "\(name).calibrations is not an array")
      XCTAssertTrue(top["portErrors"] is [String: Any], "\(name).portErrors is not an object")
      let devices = try XCTUnwrap(top["devices"] as? [Any], "\(name).devices is not an array")
      for (i, d) in devices.enumerated() { assertKeys(d, DetectedDeviceStatus.CodingKeys.self, "\(name).devices[\(i)]") }
      XCTAssertNil(top["ports"], "\(name): schema 7 has no top-level ports (studio.ports)")
      // Task 15a's timeline, every key read (v9.13: Task 16 keeps its names, nesting and order).
      let timeline = top["timeline"]
      assertKeys(timeline, TimelineStatus.CodingKeys.self, "\(name).timeline")
      let t = timeline as? [String: Any]
      assertKeys(t?["lossesBy"], TimelineStatus.LossesBy.CodingKeys.self, "\(name).timeline.lossesBy")
      assertKeys(t?["tap"], TimelineStatus.Tap.CodingKeys.self, "\(name).timeline.tap")
      assertKeys(t?["filter"], TimelineStatus.Filter.CodingKeys.self, "\(name).timeline.filter")
    }
  }

  /// Schema 7: `studio` and the objects under it, `liveDevice`, `instanceDevice`.
  private func assertStudioKeys(_ top: [String: Any], _ name: String) throws {
    assertKeys(top["studio"], StudioStatus.CodingKeys.self, "\(name).studio")
    let studio = try XCTUnwrap(top["studio"] as? [String: Any], "\(name).studio")
    XCTAssertTrue(studio["json"] is [String: Any], "\(name).studio.json is an object")
    for (i, d) in try XCTUnwrap(studio["devices"] as? [Any]).enumerated() {
      assertKeys(d, StudioDeviceStatus.CodingKeys.self, "\(name).studio.devices[\(i)]")
    }
    var owners = 0
    for (i, p) in try XCTUnwrap(studio["ports"] as? [[String: Any]]).enumerated() {
      assertKeys(p, StudioPort.CodingKeys.self, "\(name).studio.ports[\(i)]")
      if let owner = p["owner"], !(owner is NSNull) {
        assertKeys(owner, PortOwner.CodingKeys.self, "\(name).studio.ports[\(i)].owner")
        owners += 1
      }
    }
    XCTAssertEqual(owners, [Fixture.running: 3, Fixture.noDevice: 0, Fixture.modulators: 6, Fixture.foreign: 1,
                            Fixture.studioRefused: 0][name] ?? 2, name)
    XCTAssertTrue(studio["unresolved"] is [String: Any], "\(name).studio.unresolved is an object")
    if name == Fixture.studioRefused {
      assertKeys(studio["recovery"], RecoveryDraft.CodingKeys.self, "\(name).studio.recovery")
    } else {
      XCTAssertTrue(studio["recovery"] is NSNull, "\(name).studio.recovery is null unless the studio is refused")
    }
    XCTAssertTrue(studio["check"] is NSNull, "\(name).studio.check is null until Task 18")
    assertKeys(top["liveDevice"], LiveDeviceRef.CodingKeys.self, "\(name).liveDevice")
    XCTAssertTrue(top["instanceDevice"] is String, "\(name).instanceDevice")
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

  /// Schema 4: `inputs` with (schema 7) its input ports, their meters and trims, `mod`, `trim` and its result, wherever a
  /// fixture has one.
  private func assertInputsKeys(_ top: [String: Any], _ name: String) throws {
    assertKeys(top["inputs"], InputsStatus.CodingKeys.self, "\(name).inputs")
    let inputs = try XCTUnwrap(top["inputs"] as? [String: Any], "\(name).inputs")
    let ports = try XCTUnwrap(inputs["ports"] as? [[String: Any]], "\(name).inputs.ports")
    XCTAssertEqual(ports.count, 4)
    for (i, p) in ports.enumerated() {
      assertKeys(p, InputPortStatus.CodingKeys.self, "\(name).inputs.ports[\(i)]")
      assertKeys(p["meter"], InputMeterStatus.CodingKeys.self, "\(name).inputs.ports[\(i)].meter")
      if let t = p["trim"], !(t is NSNull) { assertKeys(t, InputTrimStatus.CodingKeys.self, "\(name).inputs.ports[\(i)].trim") }
    }
    assertKeys(top["mod"], ModStatus.CodingKeys.self, "\(name).mod")
    XCTAssertTrue((top["mod"] as? [String: Any])?["outputClips"] is [Any], "\(name).mod.outputClips")
    XCTAssertTrue((top["mod"] as? [String: Any])?["outputVolts"] is [String: Any], "\(name).mod.outputVolts")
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
      if let ports = inputs["ports"] as? [[String: Any]], ports.contains(where: { !($0["trim"] is NSNull) }) { seen.insert("inputs.trims") }
      let trim = try XCTUnwrap(top["trim"] as? [String: Any])
      for key in ["inputPort", "referencePort", "error", "errorDetail", "result"] where !(trim[key] is NSNull) { seen.insert("trim.\(key)") }
      let instance = try XCTUnwrap(top["instance"] as? [String: Any])
      for role in ["voice", "cv", "mixer"] {
        if let r = (instance[role] as? [String: Any])?["routes"] as? [Any], !r.isEmpty { seen.insert("\(role).routes") }
      }
    }
    XCTAssertEqual(seen, ["inputs.error", "inputs.notice", "inputs.trims", "trim.inputPort", "trim.referencePort", "trim.error",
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
    XCTAssertEqual(s.instance.voice.routes[0].source, "es8.in2")
    XCTAssertEqual(s.instance.cv.routes.map(\.id), [1])
    XCTAssertEqual(s.instance.cv.routes[0].offset, 25)
    XCTAssertEqual(s.instance.mixer.outputs, [2, 6])
    XCTAssertEqual(s.instance.mixer.outputPorts, [nil, "es8.out2", nil, nil, nil, "es8.out6", nil, nil], "schema 7: by name")
    XCTAssertEqual(s.instance.mixer.routes.map(\.index), [2])
    let i = s.inputs
    XCTAssertTrue(i.allowed)
    XCTAssertTrue(i.enabled)
    XCTAssertTrue(i.on)
    XCTAssertNil(i.error)
    XCTAssertNil(i.notice)
    XCTAssertEqual(i.lost, 15)
    XCTAssertEqual(i.nonFinite, 16)
    XCTAssertNil(i.skipped)
    XCTAssertEqual(i.ports.map(\.name), ["es8.in1", "es8.in2", "es8.in3", "es8.in4"])
    XCTAssertEqual(i.ports.map(\.label), ["ES-8 in 1", "ES-8 in 2", "ES-8 in 3", "ES-8 in 4"])
    XCTAssertEqual(i.ports.map(\.channel), [13, 14, 15, 16])
    XCTAssertEqual(i.ports[0].meter, InputMeterStatus(peak: 2.5, volts: 2.25, clip: false, delivered: true, trimmed: true,
                                                      readers: ["Bass", "Lead é"]))
    XCTAssertTrue(i.ports[1].meter.clip)
    XCTAssertFalse(i.ports[3].meter.delivered)
    XCTAssertEqual(i.ports[0].trim, InputTrimStatus(gain: 10.42, offset: -0.012, reference: "es8.out2", date: "2026-10-30T09:05:00",
                                                    checkMv: [0.8, -1.1]))
    XCTAssertNil(i.ports[1].trim)
    XCTAssertEqual(i.ports[2].trim?.reference, "es8.out5")
    XCTAssertTrue(i.ports[2].meter.trimmed, "its trim is stored")
    XCTAssertEqual(s.mod, ModStatus(routeClips: [], outputClips: ["es8.out4"], dropped: 1))
    XCTAssertEqual(s.trim, TrimRunStatus(inputPort: "es8.in1", referencePort: "es8.out2", phase: .result, step: 7, of: 7, volts: 3,
                                         error: nil, errorDetail: nil, atVolts: 0, residualMv: 0,
                                         result: TrimResultStatus(gain: 10.42, offset: -0.012, checkMv: [0.8, -1.1])))
    XCTAssertEqual([s.trim.inputPort, s.trim.referencePort], ["es8.in1", "es8.out2"], "Task 17b: the trim commands send these names")
    let d = try Fixture.snapshot(Fixture.routes)
    XCTAssertEqual(d.instance.role, "voice")
    XCTAssertEqual(d.instance.voice.routes.map(\.amount), [0.5])
    XCTAssertFalse(d.inputs.enabled)
    XCTAssertEqual(d.inputs.notice, "Inputs need microphone access")
    XCTAssertNil(d.inputs.error, "the latch is off: no input error")
    XCTAssertEqual(d.inputs.ports.map(\.channel), [13, 14, 15, 0])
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
    XCTAssertEqual(n.inputs.ports.map(\.channel), [13, 14, 15, 16])
    XCTAssertEqual(n.inputs.ports.map(\.meter), Array(repeating: InputMeterStatus(), count: 4))
    XCTAssertTrue(n.inputs.ports.allSatisfy { $0.trim == nil })
    var defaults = n.inputs
    defaults.ports = []
    XCTAssertEqual(defaults, InputsStatus())
    XCTAssertEqual(n.mod, ModStatus(outputVolts: [:]))
    XCTAssertEqual(n.trim, TrimRunStatus())
    XCTAssertEqual(n.instance.mixer, MixerSettings())
  }

  /// Schema 7: the input ports keep their order; a malformed port keeps its defaults, a non-object is skipped; a channel
  /// too large for an Int reads 0 (no trap); outputClips is a set of names, outputVolts names → numbers (null: none).
  func testSchema7InputsAndOutputsByName() throws {
    let json = """
    {"schema":7,"inputs":{"ports":[{"name":"es8.in1","label":"ES-8 in 1","channel":13,"meter":{"peak":1}},"bad",
     {"name":"es3.in2","channel":1e300,"meter":"x","trim":{"gain":9}},{"name":"es8.in3"}]},
     "mod":{"outputClips":["es8.out2",3,"es3.out1","es8.out2"],"outputVolts":{"es8.out1":1.5,"es8.out7":null,"es3.out2":"x"}}}
    """
    let s = try Snapshot.decode(Data(json.utf8))
    XCTAssertEqual(s.inputs.ports.map(\.name), ["es8.in1", "es3.in2", "es8.in3"])
    XCTAssertEqual(s.inputs.ports.map(\.channel), [13, 0, 0])
    XCTAssertEqual(s.inputs.ports.map(\.label), ["ES-8 in 1", "es3.in2", "es8.in3"], "a missing label reads the name")
    XCTAssertEqual(s.inputs.ports.map(\.meter.peak), [1, 0, 0])
    XCTAssertEqual(s.inputs.ports.map { $0.trim?.gain }, [nil, 9, nil])
    XCTAssertNil(s.inputs.port(3))
    XCTAssertEqual(s.mod.outputClips, ["es8.out2", "es3.out1"])
    XCTAssertEqual(s.mod.outputVolts, ["es8.out1": 1.5])
  }

  /// The schema-4 objects are lenient like the rest.
  func testSchema4IsLenient() throws {
    let json = """
    {"schema":7,"instance":{"voice":{"routes":[{"id":"x","source":3,"amount":"big"},7]},
     "mixer":{"outputPorts":[null,"es8.out2",3,"",null,null,null,null,"es8.out9"],"routes":{}}},
     "inputs":{"allowed":"no","ports":"none","skipped":4},
     "mod":{"routeClips":[1,"2",3],"outputClips":"es8.out1"},"trim":{"inputPort":9,"referencePort":"es8.out2","phase":"warming","result":3}}
    """
    let s = try Snapshot.decode(Data(json.utf8))
    XCTAssertEqual(s.instance.voice.routes, [RouteSettings()], "a malformed route keeps its defaults; a non-object is skipped")
    XCTAssertEqual(s.instance.voice.routes[0].source, "es8.in1")
    XCTAssertEqual(s.instance.mixer.outputPorts, [nil, "es8.out2", nil, nil, nil, nil, nil, nil], "8 slots; a non-name is empty")
    XCTAssertEqual(s.instance.mixer.outputs, [2])
    XCTAssertEqual(s.instance.mixer.routes, [])
    XCTAssertTrue(s.inputs.allowed)
    XCTAssertEqual(s.inputs.ports, [])
    XCTAssertNil(s.inputs.skipped)
    XCTAssertEqual(s.mod.routeClips, [1, 3])
    XCTAssertEqual(s.mod.outputClips, ModStatus().outputClips)
    XCTAssertNil(s.trim.inputPort)
    XCTAssertEqual(s.trim.referencePort, "es8.out2")
    XCTAssertEqual(s.trim.referencePort, "es8.out2")
    XCTAssertEqual(s.trim.phase, .unknown)
    XCTAssertNil(s.trim.result)
    var m = MixerSettings()
    m.outputs = [1, 8]
    XCTAssertEqual(m.outputPorts, ["es8.out1", nil, nil, nil, nil, nil, nil, "es8.out8"], "v0.1: slot n holds es8.out<n>")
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
    XCTAssertEqual(v.routes[4].source, "es8.in1")
    XCTAssertTrue(RouteSourceId.isGenerator(v.routes[0].source), "a generator source is no input")
    XCTAssertEqual(m.mod.values, [-2.5, 7.25, 6, 9.25])
    XCTAssertEqual(m.mod.routeClips, [8])
    // In 1 read by route 5, in 2 by Env 2 (Input): both name "Lead", as the plug-in's readers list does.
    XCTAssertEqual(m.inputs.ports.prefix(2).map(\.meter.readers), [["Lead"], ["Lead"]])
    XCTAssertEqual(m.inputs.ports.prefix(2).map(\.meter.delivered), [true, true])
    XCTAssertEqual(try Fixture.snapshot(Fixture.calibration).mod.values, [2.5, 2.5, 6.25, 6.25], "a running Voice has a bank")
    let r = try Fixture.snapshot(Fixture.running)
    XCTAssertNil(r.mod.values, "the Clock role has no bank")
    XCTAssertEqual(r.instance.voice.slots[1].auxPort, "es8.out6")
    XCTAssertEqual(r.instance.voice.mod.lfo[0], LfoSettings(shape: "square", rateMode: "sync", rateHz: 2.5, division: "1/8",
                                                            divisionKind: "dotted", phase: 90, polarity: "unipolar",
                                                            width: 25, resetOnTransport: true, resetOnNote: true))
    XCTAssertEqual(r.instance.voice.mod.env[0].releaseMs, 800)
    XCTAssertEqual(r.instance.cv.mod.env[1], EnvSettings(trigger: "input", attackMs: 1, decayMs: 2000, releaseMs: 50,
                                                         sustain: 100, curve: -1, input: 3, inputPort: "es8.in3", thresholdV: -2.5,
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
    {"schema":7,"instance":{"voice":{"mod":{"lfo":[{"shape":3,"rateHz":"fast","width":20,"resetOnNote":"yes"}],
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
    XCTAssertEqual(m.env[1].input, 0, "T16-2: an input outside 1-4 is no ES-8 jack: 0 (the selection is inputPort)")
    XCTAssertEqual(m.env[1].sustain, 70)
    XCTAssertNil(s.instance.voice.slots[0].auxPort)
    XCTAssertEqual(s.instance.cv.mod, ModulatorSettings())
    XCTAssertEqual(s.instance.mixer.mod, ModulatorSettings())
    XCTAssertNil(s.mod.values, "a value that is not a number shows none")
    XCTAssertNil(try Snapshot.decode(Data(#"{"schema":7,"mod":{"values":[1,2,3]}}"#.utf8)).mod.values)
    XCTAssertEqual(try Snapshot.decode(Data(#"{"schema":7,"mod":{"values":[1,2,3,4,5]}}"#.utf8)).mod.values, [1, 2, 3, 4])
  }

  /// Task 17b (Codex item 89), T16-2: the envelope's `inputPort` is its selection; `input` 0 (not an ES-8 jack) stays 0.
  func testTheEnvelopeInputPortDecodesAndReencodes() throws {
    let json = #"{"schema":7,"instance":{"cv":{"mod":{"env":[{"trigger":"input","input":0,"inputPort":"es9.in3"},{"trigger":"input","input":3}]}}}}"#
    let s = try Snapshot.decode(Data(json.utf8))
    let e = s.instance.cv.mod.env
    XCTAssertEqual(e[0].inputPort, "es9.in3")
    XCTAssertEqual(e[0].input, 0, "0 stays 0")
    XCTAssertNil(e[1].inputPort, "no key: nil")
    XCTAssertEqual(e[1].input, 3)
    let back = try Snapshot.decode(JSONEncoder().encode(s))
    XCTAssertEqual(back.instance.cv.mod.env, e, "re-encodes unchanged")
    let object = try XCTUnwrap(JSONSerialization.jsonObject(with: JSONEncoder().encode(e[0])) as? [String: Any])
    XCTAssertEqual(object["inputPort"] as? String, "es9.in3")
  }

  /// Schema 6 (M6): where the generators are and what each output carries.
  func testDecodesTheSchema6Objects() throws {
    let m = try Fixture.snapshot(Fixture.modulators)
    XCTAssertEqual(m.mod.phases, [0.875, 0.375, 0.5, 0.25])
    XCTAssertEqual(m.mod.stages, ["sustain", "decay"])
    XCTAssertEqual(m.mod.rates, [2, 8], "cycles per second (Codex plan round 1 #6)")
    XCTAssertEqual(m.mod.seq, 4242, "the publication's identity (Codex plan round 2 #5)")
    XCTAssertEqual(m.mod.outputVolts, ["es8.out1": 0.5, "es8.out2": -1.25, "es8.out3": 3, "es8.out4": 4.625, "es8.out5": 0,
                                       "es8.out6": 2.5, "es8.out8": 0], "schema 7: by name; out 7 (the ES-5 word) has none")
    let c = try Fixture.snapshot(Fixture.calibration)
    XCTAssertEqual(c.mod.stages, ["attack", "attack"])
    XCTAssertEqual(c.mod.rates, [1, 1])
    XCTAssertEqual(c.mod.outputVolts["es8.out1"], -0.75)
    XCTAssertNil(c.mod.outputVolts["es8.out2"], "not written as a level")
    let r = try Fixture.snapshot(Fixture.running)
    XCTAssertNil(r.mod.phases, "the Clock role has no bank: no positions, as no values")
    XCTAssertNil(r.mod.stages)
    XCTAssertNil(r.mod.rates)
    XCTAssertNil(r.mod.seq)
    XCTAssertEqual(r.mod.outputVolts, [:])
  }

  /// Schema 6 is lenient: phases are four numbers or nothing, stages two names or nothing (an unknown one reads idle);
  /// schema 7's output volts by name (a non-number is no volts; not an object: none).
  func testSchema6IsLenient() throws {
    let json = #"{"schema":7,"mod":{"phases":[0.1,0.2,"x",0.4],"stages":["decay","wobble"],"rates":[1],"outputVolts":{"es8.out1":1,"es8.out2":"x","es8.out3":null,"es8.out4":2.5}}}"#
    let s = try Snapshot.decode(Data(json.utf8))
    XCTAssertNil(s.mod.phases)
    XCTAssertNil(s.mod.rates, "two numbers or nothing")
    XCTAssertEqual(s.mod.stages, ["decay", "idle"])
    XCTAssertEqual(s.mod.outputVolts, ["es8.out1": 1, "es8.out4": 2.5])
    let t = try Snapshot.decode(Data(#"{"schema":7,"mod":{"phases":[0,0.5,1,0.25,9],"stages":["release"],"outputVolts":7}}"#.utf8))
    XCTAssertEqual(t.mod.phases, [0, 0.5, 1, 0.25])
    XCTAssertNil(t.mod.stages)
    XCTAssertNil(t.mod.rates, "absent")
    XCTAssertNil(t.mod.seq)
    XCTAssertNil(try Snapshot.decode(Data(#"{"schema":7,"mod":{"seq":"x"}}"#.utf8)).mod.seq, "a number or nothing")
    XCTAssertEqual(t.mod.outputVolts, [:])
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
    let s = try Snapshot.decode(Data(#"{"schema":7,"instanceId":3}"#.utf8))
    XCTAssertEqual(s.instanceId, 3)
    XCTAssertEqual(s.instance, InstanceState())
    XCTAssertTrue(s.instance.labelFollowsTrack)
    XCTAssertEqual(s.instance.label, "Clock")
    XCTAssertEqual(s.bridge.state, .unknown)
    XCTAssertEqual(s.config, StudioConfig(trimMs: 0, outputTrims: [:], deviceTrimMs: [:]))
    XCTAssertEqual(s.studio, StudioStatus())
    XCTAssertEqual(s.instanceDevice, "")
    XCTAssertEqual(s.liveDevice, LiveDeviceRef())
    XCTAssertEqual(s.timeline, TimelineStatus())
    XCTAssertNil(s.timeline.filter)
    XCTAssertTrue(s.devices.isEmpty)
    XCTAssertNil(s.commandError)
    XCTAssertEqual(s.hostBlockSize, 0)
    XCTAssertEqual(s.instance.voice, VoiceSettings())
    XCTAssertEqual(s.instance.voice.slots.count, 4)
    XCTAssertEqual(s.instance.cv.slots.count, 8)
    XCTAssertEqual(s.config.outputTrim("es8.out3"), .identity)
    XCTAssertEqual(s.instance.voice.slots[0].tableVoltsFs, 10, "missing reads 10")
    XCTAssertEqual(s.producer, ProducerStatus())
    XCTAssertNil(s.test)
    XCTAssertTrue(s.calibrations.isEmpty)
    XCTAssertFalse(s.bridge.clockActive)
    XCTAssertEqual(s.calibration, CalibrationStatus())
  }

  func testWrongTypedAndUnknownKeysAreTolerated() throws {
    let json = """
    {"schema":7,"instanceId":"seven","future":{"x":1},"hostSampleRate":48000,"hostBlockSize":256.0,
     "commandError":"setPort: unknown port \\"es9.out1\\"",
     "instance":{"label":42,"labelFollowsTrack":"yes","clock":{"clockPort":"es8.out2","runPort":7}},
     "portErrors":{"clock":"taken by X (clock)","run":3},
     "bridge":{"state":"warming","late":"many","sampleRate":48000,"lastEviction":"none","restartRequested":true,"rewinds":2,"registryRevision":"many"},
     "config":{"es5Enabled":false,"outputTrims":{"es8.out1":{"scale":1.01},"es8.out2":3},"deviceTrimMs":{"dev1":-1.5,"dev2":"x"}},
     "studio":{"json":5,"ports":[{"name":"es5.gate2","owner":{"instanceId":4.0,"label":"Hats"}}, 17,
               {"name":"es8.out3","reserved":"x","voltsFs":"big","verified":1}],
               "unresolved":{"es9.out1":"not in this studio","x":3},"refused":"","check":{"serial":2.0,"error":"bad"}},
     "liveDevice":{"name":"Clarett","channel":"one"},
     "devices":["A", {"uid":"u","name":"B","outputs":2.0}]}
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
    XCTAssertEqual(s.config.outputTrims, ["es8.out1": OutputTrim(scale: 1.01, offset: 0)])
    XCTAssertEqual(s.config.deviceTrimMs, ["dev1": -1.5])
    XCTAssertEqual(s.studio.json, "", "only an object (or this decoder's own encoding of one, a string) is a studio")
    XCTAssertEqual(s.studio.ports.map(\.name), ["es5.gate2", "es8.out3"])
    XCTAssertEqual(s.studio.ports[0].owner?.instanceId, 4)
    XCTAssertEqual(s.studio.ports[0].owner?.label, "Hats")
    XCTAssertEqual(s.studio.ports[0].label, "es5.gate2", "a missing label reads the name")
    XCTAssertEqual(s.studio.ports[1].reserved, "x")
    XCTAssertNil(s.studio.ports[1].voltsFs)
    XCTAssertFalse(s.studio.ports[1].verified)
    XCTAssertEqual(s.studio.unresolved, ["es9.out1": "not in this studio"])
    XCTAssertEqual(s.studio.refused, "")
    XCTAssertEqual(s.studio.check, StudioCheck(serial: 2, error: "bad"))
    XCTAssertEqual(s.liveDevice, LiveDeviceRef(uid: "", name: "Clarett", channel: 1))
    XCTAssertEqual(s.devices, [DetectedDeviceStatus(uid: "u", name: "B", outputs: 2, inputs: 0, rate: 0)])
  }

  func testSchemaIsChecked() {
    XCTAssertThrowsError(try Snapshot.decode(Data(#"{"schema":8,"instanceId":1}"#.utf8))) {
      XCTAssertEqual($0 as? SnapshotError, .unsupportedSchema(8))
    }
    // An M6 plug-in's snapshot (schema 6, Task 15a's timing keys included) is refused, not half read (no studio).
    XCTAssertThrowsError(try Snapshot.decode(Data(#"{"schema":6,"instanceId":1}"#.utf8))) {
      XCTAssertEqual($0 as? SnapshotError, .unsupportedSchema(6))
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
    XCTAssertEqual(try Snapshot.decode(Data(#"{"schema":7}"#.utf8)).schema, 7)
    XCTAssertThrowsError(try Snapshot.decode(Data("not json".utf8))) {
      XCTAssertEqual($0 as? SnapshotError, .notJSON)
    }
    XCTAssertThrowsError(try Snapshot.decode(Data("[1,2]".utf8))) {
      XCTAssertEqual($0 as? SnapshotError, .notAnObject)
    }
    XCTAssertEqual(SnapshotError.unsupportedSchema(8).description,
                   "the plug-in sent snapshot schema 8; this editor reads schema 7")
  }

  /// Short, long and wrong-typed arrays: the slots are padded or cut to 4 / 8, a non-object slot is the default at its index;
  /// schema 7's output trims by name (the old per-index arrays are not read).
  func testSchema2ArraysAreFitted() throws {
    let json = """
    {"schema":7,
     "instance":{"voice":{"voices":2.0,"slots":[{"pitchPort":"es8.out1","table":7},"x",{"gatePort":"es5.gate1"}]},
                 "cv":{"slots":[{"port":"es8.out2","range":"pm5","slewMs":"slow"},1,{"port":"es8.out3"},3,4,5,6,7,{"port":"es8.out4"},{}]}},
     "config":{"es8OutScale":[1.01,1.02],"outputTrims":{"es8.out1":{"offset":0.01},"es3.out2":{"scale":"x","offset":0.02}}},
     "producer":{"overflow":4.0,"activeVoices":"two"},
     "test":{"port":"es8.out2","volts":-1.5},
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
    XCTAssertEqual(s.config.outputTrims, ["es8.out1": OutputTrim(scale: 1, offset: 0.01), "es3.out2": OutputTrim(scale: 1, offset: 0.02)])
    XCTAssertEqual(s.config.outputTrim("es8.out2"), .identity)
    XCTAssertEqual(s.producer, ProducerStatus(overflow: 4, activeVoices: 0, settingsPushFailures: 0))
    XCTAssertEqual(s.test, TestLevel(port: "es8.out2", volts: -1.5, pending: false), "a missing pending reads false")
    XCTAssertEqual(s.calibrations, ["A", "B"])
  }

  func testVoicesAreClamped() throws {
    for (raw, want) in [("0", 1), ("9", 4), ("-3", 1), ("2", 2), ("4.0", 4)] {
      let s = try Snapshot.decode(Data(#"{"schema":7,"instance":{"voice":{"voices":\#(raw)}}}"#.utf8))
      XCTAssertEqual(s.instance.voice.voices, want, raw)
    }
  }

  func testPendingTestLevelDecodes() throws {
    let s = try Snapshot.decode(Data(#"{"schema":7,"test":{"port":"es8.out1","volts":2.5,"pending":true}}"#.utf8))
    XCTAssertEqual(s.test, TestLevel(port: "es8.out1", volts: 2.5, pending: true))
  }

  /// Schema 7 (Decision 37, Step 6b): topology A's studio: the instance's device, the ES-3 claim, an unresolved reference,
  /// an offline device; a generic interface's volts, its unverified type and its AC-coupled input.
  func testDecodesTheSchema7Studio() throws {
    let s = try Fixture.snapshot(Fixture.studioA)
    XCTAssertEqual(s.instanceDevice, "dev1")
    XCTAssertEqual(s.liveDevice, LiveDeviceRef(uid: "CL-UID", name: "Clarett 8Pre", channel: 1))
    XCTAssertEqual(s.studio.devices, [StudioDeviceStatus(id: "dev1", uid: "ES8-UID", name: "ES-8", status: "running", error: ""),
                                      StudioDeviceStatus(id: "dev2", uid: "MOTU-UID", name: "UltraLite-mk5", status: "offline", error: "")])
    XCTAssertEqual(s.studio.unresolved, ["es9.out1": "not in this studio"])
    XCTAssertEqual(s.portErrors["cv2"], "es9.out1 — not in this studio")
    let byName = Dictionary(uniqueKeysWithValues: s.studio.ports.map { ($0.name, $0) })
    XCTAssertEqual(byName["es3.out2"]?.owner, PortOwner(instanceId: 4, label: "Mod", role: "cv", signal: "cv1"))
    XCTAssertEqual(byName["es3.out2"]?.label, "ES-3 out 2")
    XCTAssertEqual(byName["es3.out2"]?.channel, 10)
    XCTAssertEqual(byName["es3.out2"]?.voltsFs, 10)
    XCTAssertEqual(byName["es3.out2"]?.verified, true)
    // The generic interface (Decision 56): its outputs at 8.5 V, an unverified type; its AC-coupled input reserved.
    XCTAssertEqual(byName["generic.out1"]?.voltsFs, 8.5)
    XCTAssertEqual(byName["generic.out1"]?.verified, false)
    XCTAssertEqual(byName["generic.out1"]?.device, "dev2")
    XCTAssertEqual(byName["generic.in1"]?.kind, "input")
    XCTAssertEqual(byName["generic.in1"]?.voltsFs, 10)
    XCTAssertEqual(byName["generic.in1"]?.available, false)
    XCTAssertEqual(byName["generic.in1"]?.reserved, "AC-coupled: cannot carry CV")
    XCTAssertEqual(byName["es5.gate1"]?.voltsFs, nil)
    XCTAssertEqual(s.config.outputTrims["es3.out2"], OutputTrim(scale: 0.99, offset: 0))
    XCTAssertEqual(s.config.deviceTrimMs, ["dev1": -1.25])
    XCTAssertEqual(s.config.deviceBufferFrames, ["dev1": 128], "Task 18: the Hardware page's buffer size")
    XCTAssertEqual(s.mod.outputVolts["es3.out2"], -2.5)
    XCTAssertEqual(s.mod.outputVolts.count, 1)
    XCTAssertEqual(s.inputs.ports.map(\.name), ["es8.in1", "es8.in2", "es8.in3", "es8.in4"], "the instance's device's inputs")
    XCTAssertEqual(RouteText.source("es8.in1", s), "ES-8 in 1 (ES-8 1)")
    XCTAssertEqual(s.devices.map(\.uid), ["ES8-UID", "CL-UID"])
    // The studio's JSON is config.json v3's (sorted keys), the text the Hardware page reads (Task 18).
    let studio = try XCTUnwrap(try JSONSerialization.jsonObject(with: Data(s.studio.json.utf8)) as? [String: Any])
    XCTAssertEqual(Set(studio.keys), ["devices", "liveDevice", "modules", "nextDeviceId"])
    XCTAssertEqual((studio["modules"] as? [[String: Any]])?.map { $0["id"] as? String }, ["es8", "es3", "es5", "generic"])
    XCTAssertTrue(s.studio.json.contains(#""outVolts":8.5"#), s.studio.json)
    XCTAssertTrue(s.studio.json.hasPrefix(#"{"devices":"#), "sorted keys")
    // Every fixture: no check; no recovery draft but the refused studio's (T16-4).
    for name in Fixture.all {
      let f = try Fixture.snapshot(name)
      XCTAssertEqual(f.studio.recovery == nil, name != Fixture.studioRefused, name)
      XCTAssertNil(f.studio.check, name)
      XCTAssertFalse(f.studio.json.isEmpty, name)
    }
  }

  /// Task 15a's timing keys in schema 7 (v9.7, v9.13): the foreign fixture's bridge and timeline, every field decoded, and
  /// kept through an encode and decode.
  func testDecodesTheForeignEnginesTiming() throws {
    let s = try Fixture.snapshot(Fixture.foreign)
    let b = s.bridge
    XCTAssertTrue(b.foreign)
    XCTAssertEqual(b.commonDelayMs, 6.0)
    XCTAssertEqual(b.deltaMs, 5.833)
    XCTAssertEqual(b.liveBlocksHeld, 8)
    XCTAssertEqual([b.cuts, b.cutFenced], [1, 2])
    // Task 15c: that cut is one eligible event (no discard); the record's totals are the snapshot's dropped and cuts.
    XCTAssertEqual(b.cutRecord, BridgeStatus.CutRecord(eligibleCuts: 1, events: 1, cutFenced: 2))
    XCTAssertEqual(b.unanchored, 0)
    XCTAssertEqual(try Snapshot.decode(try JSONEncoder().encode(s)).bridge.cutRecord, b.cutRecord, "preserved through a round trip")
    // Task 15c (GD-3): the engine's last restart and its cause.
    XCTAssertEqual(b.restarts, [RestartAttempt(attempt: 1, cause: "buffer", device: "ES-8", detail: "buffer 128 -> 64",
                                               fromGeneration: 1, toGeneration: 4, result: "started")])
    XCTAssertEqual(try Snapshot.decode(try JSONEncoder().encode(s)).bridge.restarts, b.restarts, "preserved through a round trip")
    XCTAssertEqual(b.liveDevice, "Clarett 8Pre")
    XCTAssertEqual(b.liveError, "")
    XCTAssertEqual(b.liveRate, 48000)
    XCTAssertEqual(b.liveBufferFrames, 256)
    XCTAssertEqual(b.residuals, ["ES-3: +0.4 ms against ES-8"])
    XCTAssertEqual(b.deviceNotices, ["ES-3 is on a drift-corrected sub-device"])
    XCTAssertEqual(s.timeline, TimelineStatus(held: true, reason: "dropout", locks: 1, losses: 1, maxBlocksPerCycle: 2, lastLoss: "dropout",
                                              lossesBy: TimelineStatus.LossesBy(dropout: 1),
                                              tap: TimelineStatus.Tap(before: 3, after: 1197), liveBreaks: 1, liveGeneration: 2,
                                              liveGaps: 1,
                                              filter: TimelineStatus.Filter(liveReanchors: 2, liveOutliers: 37, deviceReanchors: 1,
                                                                            deviceOutliers: 4, liveLargeOutliers: 3, tapEarlyStarts: 1,
                                                                            livePeriodPpm: -12.5, liveLastRestart: "step")))
    XCTAssertEqual(try Snapshot.decode(try JSONEncoder().encode(s)).timeline, s.timeline, "preserved through a round trip")
    XCTAssertEqual(s.instance.label, "Clock T")
  }

  /// T16-4: the device statuses BuildSnapshot gives (a studio device whose UID is not detected is offline), and a refused
  /// studio: the refusal, the keys as written, the recovery draft with its trims, the bridge stopped with the reason.
  func testDeviceStatusesAndTheRefusedStudio() throws {
    let f = try Fixture.snapshot(Fixture.foreign)
    XCTAssertEqual(f.studio.devices.map(\.status), ["running", "offline"], "MOTU-UID is not among the detected devices")
    let r = try Fixture.snapshot(Fixture.studioRefused)
    let why = try XCTUnwrap(r.studio.refused)
    XCTAssertTrue(why.contains("esx8md"), why)
    XCTAssertTrue(r.studio.json.contains("\"esx8md\""), "the studio as written, not the defaults")
    XCTAssertEqual(r.bridge.state, .stopped)
    XCTAssertEqual(r.bridge.error, "config.json: studio refused: \(why)")
    let recovery = try XCTUnwrap(r.studio.recovery)
    XCTAssertEqual(recovery.outputTrims["es8.out1"], OutputTrim(scale: 1.002, offset: 0.001))
    XCTAssertTrue(recovery.studio.contains("\"modules\""))
    for name in Fixture.all where name != Fixture.studioRefused {
      XCTAssertNil(try Fixture.snapshot(name).studio.refused, name)
    }
  }

  /// The timeline is lenient: a missing count reads 0, a missing reason "none", a missing filter nil.
  func testTimelineIsLenient() throws {
    let t = try Snapshot.decode(Data(#"{"schema":7,"timeline":{"held":"yes","locks":2.0,"lossesBy":{"stale":"x","dropout":3},"tap":7}}"#.utf8)).timeline
    XCTAssertFalse(t.held)
    XCTAssertEqual(t.reason, "none")
    XCTAssertEqual(t.lastLoss, "none")
    XCTAssertEqual(t.locks, 2)
    XCTAssertEqual(t.lossesBy, TimelineStatus.LossesBy(dropout: 3))
    XCTAssertEqual(t.tap, TimelineStatus.Tap())
    XCTAssertNil(t.filter)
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
    {"schema":7,"calibration":{"voice":7,"phase":"warming","asking":"yes","inputs":[{"device":"A","uid":"a","channels":["In 1",2]},3],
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
    XCTAssertEqual(try Snapshot.decode(Data(#"{"schema":7,"calibration":"x"}"#.utf8)).calibration, CalibrationStatus())
  }
}
