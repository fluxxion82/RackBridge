import XCTest
@testable import RackBridgeUICore

/// The plug-in's own output: `rackbridge::plugin::snapshotJson()` (RackBridge/snapshot_json.cpp) wrote these
/// files, and tests/snapshot_golden.cpp (run by tests/run_snapshot_golden.sh from `check.sh --plugin`) fails as
/// soon as that function's output differs from them by a byte. Decoding them here ties the Swift decoder to the
/// bytes the plug-in sends.
enum Fixture {
  static let running = "snapshot-running"
  static let noDevice = "snapshot-no-device"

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
    XCTAssertEqual(s.schema, 1)
    XCTAssertEqual(s.instanceId, 7)
    XCTAssertEqual(s.hostSampleRate, 48000)
    XCTAssertEqual(s.hostBlockSize, 512)
    XCTAssertEqual(s.lastBlockFrames, 256)
    XCTAssertEqual(s.lastCycleOffset, 256)
    XCTAssertEqual(s.commandError, "setPort: unknown port \"es9.out1\"")
    XCTAssertEqual(s.instance.version, 1)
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
    XCTAssertEqual(b.clockOwner, 7)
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
    XCTAssertEqual(s.config, StudioConfig(deviceName: "Clarett", es5Enabled: true, trimMs: -0.4))
    XCTAssertEqual(s.ports.map(\.id), PortRef.all.map(\.id))
    XCTAssertEqual(s.ports[0].owner, PortOwner(instanceId: 2, label: "Drums é", role: "clock", signal: "clock"))
    XCTAssertEqual(s.ports[6].reserved, "ES-5 data")
    XCTAssertEqual(s.ports[8].owner, PortOwner(instanceId: 7, label: "Clock A", role: "clock", signal: "clock"))
    XCTAssertEqual(s.ports[9].owner?.signal, "run")
    XCTAssertEqual(s.ports.filter { $0.owner == nil && $0.reserved == nil }.count, 12)
    XCTAssertEqual(s.devices, ["Clarett 8Pre", "MacBook Pro Speakers"])

    // What the editor makes of it.
    XCTAssertEqual(StatusText.statusLine(b), "Running · Clarett 8Pre · 48 kHz · 512 frames")
    XCTAssertEqual(StatusText.blockLine(s), "Live block 512 · device buffer 512 · last block 256 · offset 256")
    XCTAssertEqual(Notices.list(for: s).map(\.id), ["command", "rewind", "bridgeWarning"])
    let rows = PortTable.rows(ports: s.ports, thisInstance: s.instanceId, es5Enabled: s.config.es5Enabled, signal: .reset)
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
    XCTAssertTrue(s.devices.isEmpty)
    XCTAssertEqual(s.ports.map(\.id), PortRef.all.map(\.id))
    XCTAssertTrue(s.ports.allSatisfy { $0.owner == nil })
    XCTAssertEqual(s.ports.compactMap(\.reserved), ["ES-5 data"])

    XCTAssertEqual(StatusText.statusLine(s.bridge), "Stopped · Clarett")
    XCTAssertEqual(StatusText.blockLine(s), "Live block 512 · device buffer – · last block – · offset 0")
    XCTAssertTrue(Notices.list(for: s).isEmpty)
    let rows = PortTable.rows(ports: s.ports, thisInstance: s.instanceId, es5Enabled: s.config.es5Enabled)
    XCTAssertEqual(rows.filter(\.selectable).count, 15)
    XCTAssertEqual(rows.first { !$0.selectable }?.title, "ES-8 out 7 — ES-5 data")
  }

  /// Every key the decoder reads (each struct's `CodingKeys`) is in the plug-in's output, and every key the
  /// plug-in writes is read: a key renamed or dropped on either side fails here.
  func testTheDecoderReadsExactlyThePlugInsKeys() throws {
    for name in [Fixture.running, Fixture.noDevice] {
      let top = try Fixture.object(name)
      assertKeys(top, Snapshot.CodingKeys.self, "\(name)")
      let instance = top["instance"]
      assertKeys(instance, InstanceState.CodingKeys.self, "\(name).instance")
      assertKeys((instance as? [String: Any])?["clock"], ClockSettings.CodingKeys.self, "\(name).instance.clock")
      let bridge = top["bridge"]
      assertKeys(bridge, BridgeStatus.CodingKeys.self, "\(name).bridge")
      let eviction = (bridge as? [String: Any])?["lastEviction"]
      if name == Fixture.running {
        assertKeys(eviction, Eviction.CodingKeys.self, "\(name).bridge.lastEviction")
      } else {
        XCTAssertTrue(eviction is NSNull, "\(name).bridge.lastEviction should be null")
      }
      assertKeys(top["config"], StudioConfig.CodingKeys.self, "\(name).config")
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
      XCTAssertEqual(owners, name == Fixture.running ? 3 : 0)
    }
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
    let s = try Snapshot.decode(Data(#"{"schema":1,"instanceId":3}"#.utf8))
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
  }

  func testWrongTypedAndUnknownKeysAreTolerated() throws {
    let json = """
    {"schema":1,"instanceId":"seven","future":{"x":1},"hostSampleRate":48000,"hostBlockSize":256.0,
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
    XCTAssertThrowsError(try Snapshot.decode(Data(#"{"schema":2,"instanceId":1}"#.utf8))) {
      XCTAssertEqual($0 as? SnapshotError, .unsupportedSchema(2))
    }
    XCTAssertThrowsError(try Snapshot.decode(Data(#"{"instanceId":1}"#.utf8))) {
      XCTAssertEqual($0 as? SnapshotError, .missingSchema)
    }
    XCTAssertThrowsError(try Snapshot.decode(Data(#"{"schema":"1"}"#.utf8))) {
      XCTAssertEqual($0 as? SnapshotError, .unsupportedSchema(-1))
    }
    // A fractional schema is not truncated to 1.
    for bad in [#"{"schema":1.9}"#, #"{"schema":1.5,"instanceId":1}"#, #"{"schema":0.9}"#, #"{"schema":null}"#] {
      XCTAssertThrowsError(try Snapshot.decode(Data(bad.utf8)), bad) {
        XCTAssertEqual($0 as? SnapshotError, .unsupportedSchema(-1), bad)
      }
    }
    XCTAssertEqual(try Snapshot.decode(Data(#"{"schema":1}"#.utf8)).schema, 1)
    XCTAssertThrowsError(try Snapshot.decode(Data("not json".utf8))) {
      XCTAssertEqual($0 as? SnapshotError, .notJSON)
    }
    XCTAssertThrowsError(try Snapshot.decode(Data("[1,2]".utf8))) {
      XCTAssertEqual($0 as? SnapshotError, .notAnObject)
    }
    XCTAssertEqual(SnapshotError.unsupportedSchema(2).description,
                   "the plug-in sent snapshot schema 2; this editor reads schema 1")
  }

  func testEncodingRoundTrips() throws {
    let s = try Fixture.snapshot(Fixture.running)
    let again = try Snapshot.decode(try JSONEncoder().encode(s))
    XCTAssertEqual(again, s)
  }
}
