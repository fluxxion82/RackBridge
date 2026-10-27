import XCTest
@testable import RackBridgeUICore

/// A full schema-1 snapshot as `RackBridge::SnapshotJson()` writes it (nlohmann: sorted keys, doubles with a
/// fraction), with the device running.
let runningSnapshotJSON = """
{"bridge":{"badCycles":0,"bufferFrames":512,"clockOwner":7,"cycles":123456,"device":"Clarett 8Pre","dropped":0,\
"error":"","evicted":1,"generation":3,"instances":2,"late":0,"lateAnchors":0,\
"lastEviction":{"instanceId":9,"label":"Bass","port":"es8.out7","reason":"ES-5 data"},\
"overloads":2,"pushFailures":0,"rejected":0,"renderOrder":"after-host","restartRequested":false,"rewinds":0,\
"sampleRate":44100.0,"state":"running","warning":"","zombies":0},\
"commandError":null,\
"config":{"deviceName":"Clarett","es5Enabled":true,"trimMs":-0.4},\
"devices":["Clarett 8Pre","MacBook Pro Speakers"],\
"hostBlockSize":512,"hostSampleRate":44100.0,\
"instance":{"clock":{"clockPort":"es5.gate1","resetPort":"es5.gate3","runPort":null},"label":"Clock",\
"labelFollowsTrack":true,"role":"clock","version":1},\
"instanceId":7,"lastBlockFrames":512,\
"portErrors":{"reset":"taken by Drums (gate 1)"},\
"ports":[{"id":"es8.out1","owner":null,"reserved":null},{"id":"es8.out7","owner":null,"reserved":"ES-5 data"},\
{"id":"es5.gate1","owner":{"instanceId":7,"label":"Clock","role":"clock","signal":"clock"},"reserved":null},\
{"id":"es5.gate3","owner":{"instanceId":2,"label":"Drums","role":"triggers","signal":"gate 1"},"reserved":null}],\
"schema":1}
"""

/// What the plug-in sends under RACKBRIDGE_NO_DEVICE before any audio ran (the device never opens).
let noDeviceSnapshotJSON = """
{"bridge":{"badCycles":0,"bufferFrames":0,"clockOwner":0,"cycles":0,"device":"Clarett",\
"dropped":0,"error":"device disabled by RACKBRIDGE_NO_DEVICE","evicted":0,"generation":0,"instances":1,"late":0,\
"lastEviction":null,"lateAnchors":0,"overloads":0,"pushFailures":0,"rejected":0,"renderOrder":"unknown",\
"restartRequested":false,"rewinds":0,"sampleRate":0.0,"state":"error","warning":"","zombies":0},\
"commandError":null,"config":{"deviceName":"Clarett","es5Enabled":true,"trimMs":0.0},"devices":[],\
"hostBlockSize":512,"hostSampleRate":44100.0,"instance":{"clock":{"clockPort":null,"resetPort":null,"runPort":null},\
"label":"Clock","labelFollowsTrack":true,"role":"clock","version":1},"instanceId":1,"lastBlockFrames":0,\
"portErrors":{},"ports":[{"id":"es8.out1","owner":null,"reserved":null}],"schema":1}
"""

/// Logged (RACKBRIDGE_LOG=1) by the standalone app under RACKBRIDGE_NO_DEVICE before any real-time block: the
/// bridge has not tried to start yet, so it reads "stopped" without an error (the "error" state above comes with
/// the first start attempt).
let appBeforeAudioSnapshotJSON = """
{"bridge":{"badCycles":0,"bufferFrames":0,"clockOwner":0,"cycles":0,"device":"Clarett","dropped":0,"error":"",\
"evicted":0,"generation":0,"instances":1,"lastEviction":null,"late":0,"lateAnchors":0,"overloads":0,"pushFailures":0,\
"rejected":0,"renderOrder":"unknown","restartRequested":false,"rewinds":0,"sampleRate":0.0,"state":"stopped",\
"warning":"","zombies":0},"commandError":null,"config":{"deviceName":"Clarett","es5Enabled":true,"trimMs":0.0},\
"devices":[],"hostBlockSize":512,"hostSampleRate":48000.0,"instance":{"clock":{"clockPort":null,"resetPort":null,\
"runPort":null},"label":"Clock","labelFollowsTrack":true,"role":"clock","version":1},"instanceId":16,\
"lastBlockFrames":0,"portErrors":{},"ports":[{"id":"es8.out1","owner":null,"reserved":null},\
{"id":"es8.out2","owner":null,"reserved":null},{"id":"es8.out3","owner":null,"reserved":null},\
{"id":"es8.out4","owner":null,"reserved":null},{"id":"es8.out5","owner":null,"reserved":null},\
{"id":"es8.out6","owner":null,"reserved":null},{"id":"es8.out7","owner":null,"reserved":"ES-5 data"},\
{"id":"es8.out8","owner":null,"reserved":null},{"id":"es5.gate1","owner":null,"reserved":null},\
{"id":"es5.gate2","owner":null,"reserved":null},{"id":"es5.gate3","owner":null,"reserved":null},\
{"id":"es5.gate4","owner":null,"reserved":null},{"id":"es5.gate5","owner":null,"reserved":null},\
{"id":"es5.gate6","owner":null,"reserved":null},{"id":"es5.gate7","owner":null,"reserved":null},\
{"id":"es5.gate8","owner":null,"reserved":null}],"schema":1}
"""

final class SnapshotTests: XCTestCase {
  func testDecodesAFullRunningSnapshot() throws {
    let s = try Snapshot.decode(Data(runningSnapshotJSON.utf8))
    XCTAssertEqual(s.schema, 1)
    XCTAssertEqual(s.instanceId, 7)
    XCTAssertEqual(s.hostSampleRate, 44100)
    XCTAssertEqual(s.hostBlockSize, 512)
    XCTAssertEqual(s.lastBlockFrames, 512)
    XCTAssertNil(s.commandError)
    XCTAssertEqual(s.instance.version, 1)
    XCTAssertEqual(s.instance.role, "clock")
    XCTAssertEqual(s.instance.label, "Clock")
    XCTAssertTrue(s.instance.labelFollowsTrack)
    XCTAssertEqual(s.instance.clock.clockPort, "es5.gate1")
    XCTAssertNil(s.instance.clock.runPort)
    XCTAssertEqual(s.instance.clock[.reset], "es5.gate3")
    XCTAssertEqual(s.portErrors, ["reset": "taken by Drums (gate 1)"])
    XCTAssertEqual(s.bridge.state, .running)
    XCTAssertEqual(s.bridge.device, "Clarett 8Pre")
    XCTAssertEqual(s.bridge.sampleRate, 44100)
    XCTAssertEqual(s.bridge.bufferFrames, 512)
    XCTAssertEqual(s.bridge.generation, 3)
    XCTAssertEqual(s.bridge.instances, 2)
    XCTAssertEqual(s.bridge.clockOwner, 7)
    XCTAssertEqual(s.bridge.renderOrder, "after-host")
    XCTAssertEqual(s.bridge.overloads, 2)
    XCTAssertEqual(s.bridge.cycles, 123456)
    XCTAssertEqual(s.bridge.evicted, 1)
    XCTAssertEqual(s.bridge.lastEviction, Eviction(port: "es8.out7", instanceId: 9, label: "Bass", reason: "ES-5 data"))
    XCTAssertFalse(s.bridge.restartRequested)
    XCTAssertEqual(s.config, StudioConfig(deviceName: "Clarett", es5Enabled: true, trimMs: -0.4))
    XCTAssertEqual(s.ports.count, 4)
    XCTAssertEqual(s.ports[1].reserved, "ES-5 data")
    XCTAssertEqual(s.ports[2].owner, PortOwner(instanceId: 7, label: "Clock", role: "clock", signal: "clock"))
    XCTAssertEqual(s.devices, ["Clarett 8Pre", "MacBook Pro Speakers"])
  }

  func testDecodesTheNoDeviceSnapshot() throws {
    let s = try Snapshot.decode(Data(noDeviceSnapshotJSON.utf8))
    XCTAssertEqual(s.bridge.state, .error)
    XCTAssertEqual(s.bridge.error, "device disabled by RACKBRIDGE_NO_DEVICE")
    XCTAssertEqual(s.bridge.renderOrder, "unknown")
    XCTAssertNil(s.bridge.lastEviction)
    XCTAssertEqual(s.bridge.sampleRate, 0)
    XCTAssertTrue(s.devices.isEmpty)
    XCTAssertEqual(s.instance.clock, ClockSettings())
    XCTAssertTrue(s.portErrors.isEmpty)
    XCTAssertEqual(StatusText.statusLine(s.bridge), "Error · device disabled by RACKBRIDGE_NO_DEVICE")
    XCTAssertTrue(Notices.list(for: s).isEmpty)
  }

  func testDecodesTheAppSnapshotBeforeAnyAudio() throws {
    let s = try Snapshot.decode(Data(appBeforeAudioSnapshotJSON.utf8))
    XCTAssertEqual(s.instanceId, 16)
    XCTAssertEqual(s.bridge.state, .stopped)
    XCTAssertEqual(StatusText.statusLine(s.bridge), "Stopped · Clarett")
    XCTAssertEqual(s.ports.count, 16)
    let rows = PortTable.rows(ports: s.ports, thisInstance: s.instanceId, es5Enabled: s.config.es5Enabled)
    XCTAssertEqual(rows.filter(\.selectable).count, 15)
    XCTAssertEqual(rows.first { !$0.selectable }?.title, "ES-8 out 7 — ES-5 data")
    XCTAssertTrue(Notices.list(for: s).isEmpty)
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
     "bridge":{"state":"warming","late":"many","sampleRate":48000,"lastEviction":"none","restartRequested":true,"rewinds":2},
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
    let s = try Snapshot.decode(Data(runningSnapshotJSON.utf8))
    let again = try Snapshot.decode(try JSONEncoder().encode(s))
    XCTAssertEqual(again, s)
  }
}
