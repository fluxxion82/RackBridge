import XCTest
@testable import RackBridgeUICore

/// Hardware page 0.2.1 (step 5c): the timing trim in 0.01 ms steps through the whole path: the field's rule
/// (`TrimMs.deviceClamped`), its text (`StatusText.deviceTrim`), the edit the page keeps, the Apply command and the
/// saved value read back (the engine's half: test_studio_apply.cpp). The process-wide trim keeps 0.1 ms.
final class DeviceTrimTests: XCTestCase {
  func snapshot() throws -> Snapshot {
    let url = try XCTUnwrap(Bundle.module.url(forResource: "snapshot-studio-a", withExtension: "json", subdirectory: "Fixtures"))
    return try Snapshot.decode(Data(contentsOf: url))
  }

  func testTheDeviceRuleKeepsHundredthsAndTheProcessWideRuleTenths() {
    XCTAssertEqual(TrimMs.deviceStep, 0.01)
    XCTAssertEqual(TrimMs.step, 0.1, "the Device page's Trim keeps 0.1 ms")
    XCTAssertEqual(TrimMs.deviceClamped(-0.45), -0.45)
    XCTAssertEqual(TrimMs.deviceClamped(-0.454), -0.45)
    XCTAssertEqual(TrimMs.deviceClamped(0.125), 0.13)
    XCTAssertEqual(TrimMs.deviceClamped(80), TrimMs.limit)
    XCTAssertEqual(TrimMs.deviceClamped(.nan), 0)
    XCTAssertEqual(TrimMs.clamped(-0.45), -0.5, "the process-wide rule is unchanged")
  }

  func testTheTextHasTwoDecimals() {
    XCTAssertEqual(StatusText.deviceTrim(-0.45), "-0.45 ms")
    XCTAssertEqual(StatusText.deviceTrim(0), "0.00 ms")
    XCTAssertEqual(StatusText.deviceTrim(-0.001), "0.00 ms")
    XCTAssertEqual(StatusText.deviceTrim(1.5), "+1.50 ms")
    XCTAssertEqual(StatusText.trim(-0.45), "-0.5 ms", "the Device page's text is unchanged")
  }

  /// The text field: typed with or without "ms", a comma or "−"; shown as the readout.
  func testTheFieldsFormat() {
    let f = NumericFormat.deviceTrim
    XCTAssertEqual(f.parse("-0.45"), -0.45)
    XCTAssertEqual(f.parse("−0.45 ms"), -0.45)
    XCTAssertEqual(f.parse("-0,45"), -0.45)
    XCTAssertNil(f.parse("abc"))
    XCTAssertEqual(f.text(-0.45), "-0.45 ms")
  }

  /// -0.45 entered, applied, saved and shown again as "-0.45 ms".
  func testMinusPointFourFiveRoundTrips() throws {
    var s = try snapshot()
    var p = HardwarePage()
    _ = p.follow(s, busy: false)
    p.edit(trim: "dev1", ms: -0.45)
    XCTAssertEqual(p.deviceTrim("dev1", s), -0.45)
    XCTAssertEqual(StatusText.deviceTrim(p.deviceTrim("dev1", s)), "-0.45 ms")
    _ = p.nextCheck()
    s.studio.check = StudioCheck(serial: 1, error: "")
    let command = p.applyCommand(s)
    guard case .setStudio(_, let trims, _, _, _) = command else { return XCTFail("not setStudio") }
    XCTAssertEqual(trims, ["dev1": -0.45])
    let wire = try XCTUnwrap(JSONSerialization.jsonObject(with: command.payload) as? [String: Any])
    XCTAssertEqual((wire["deviceTrimMs"] as? [String: Double])?["dev1"], -0.45, "sent as -0.45, not rounded")
    XCTAssertTrue(String(decoding: command.payload, as: UTF8.self).contains(#""dev1":-0.45"#))
    // The plug-in saved it (test_studio_apply.cpp) and the next snapshot carries it.
    p.applied()
    var after = s
    after.config.deviceTrimMs = ["dev1": -0.45]
    _ = p.follow(after, busy: false)
    XCTAssertEqual(StatusText.deviceTrim(p.deviceTrim("dev1", after)), "-0.45 ms")
  }

  /// The field is greyed while Live plays on this interface: the empty record ("The same interface") standing for it,
  /// or (review of 0.2.1, finding 3) Live's record and this one resolving to the same connected device by the engine's
  /// UID/name rule; when either is not connected, only the empty record greys it.
  func testLivePlaysOnThisInterface() {
    let es8 = DetectedDevice(uid: "es8-uid", name: "ES-8", outputs: 16, inputs: 12)
    let clarett = DetectedDevice(uid: "cl-uid", name: "Clarett 8Pre", outputs: 26, inputs: 20)
    let motu = DetectedDevice(uid: "m-uid", name: "MOTU", outputs: 8, inputs: 8)
    let detected = [es8, clarett, motu]
    var d = HardwareDraft()
    d.devices = [DraftDevice(id: "dev1", uid: "es8-uid", name: "ES-8"), DraftDevice(id: "dev2", uid: "m-uid", name: "MOTU")]
    d.addBase("es8", device: "dev1")
    XCTAssertTrue(d.livePlaysOn("dev1", detected: detected), "the empty record stands for module es8's device")
    XCTAssertFalse(d.livePlaysOn("dev2", detected: detected))
    XCTAssertTrue(d.livePlaysOn("dev1", detected: []), "the empty record needs no connected device")
    XCTAssertTrue(d.livePlaysOnOwnInterface(detected: detected))
    d.liveDevice = DraftLiveDevice(uid: "es8-uid", name: "ES-8", channel: 3)
    XCTAssertTrue(d.livePlaysOnOwnInterface(detected: detected), "naming the same interface explicitly counts too")
    d.liveDevice = DraftLiveDevice(uid: "cl-uid", name: "Clarett 8Pre", channel: 1)
    XCTAssertFalse(d.livePlaysOn("dev1", detected: detected), "Live on another interface: the trim applies")
    XCTAssertFalse(d.livePlaysOnOwnInterface(detected: detected))
    d.liveDevice = DraftLiveDevice(uid: "m-uid", name: "MOTU", channel: 1)
    XCTAssertTrue(d.livePlaysOn("dev2", detected: detected), "Live's record names this interface")
    // The recovery draft's "Clarett" (no UID) and Live on the detected "Clarett 8Pre": the same device.
    var r = HardwareDraft()
    r.devices = [DraftDevice(id: "dev1", uid: "", name: "Clarett")]
    r.liveDevice = DraftLiveDevice(uid: "cl-uid", name: "Clarett 8Pre", channel: 1)
    XCTAssertTrue(r.livePlaysOn("dev1", detected: detected), "resolved by the name rule to the same device")
    XCTAssertFalse(r.livePlaysOn("dev1", detected: [es8]), "not connected: only the empty record greys it")
    // Equal stored names that resolve to different devices are not the same interface.
    var n = HardwareDraft()
    n.devices = [DraftDevice(id: "dev1", uid: "a-uid", name: "USB Audio")]
    n.liveDevice = DraftLiveDevice(uid: "b-uid", name: "USB Audio", channel: 1)
    let twins = [DetectedDevice(uid: "a-uid", name: "USB Audio", outputs: 2, inputs: 2),
                 DetectedDevice(uid: "b-uid", name: "USB Audio", outputs: 2, inputs: 2)]
    XCTAssertFalse(n.livePlaysOn("dev1", detected: twins))
  }
}
