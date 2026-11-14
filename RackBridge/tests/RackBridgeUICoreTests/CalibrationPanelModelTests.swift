import XCTest
@testable import RackBridgeUICore

final class CalibrationPanelModelTests: XCTestCase {
  /// The Clarett 8Pre Thunderbolt's inputs as CoreAudio names them (measured 2026-10-29): ES-8 in 1 over ADAT is 13.
  private static let clarettChannels = (1...8).map { "Input \($0)" } + ["S/PDIF 1", "S/PDIF 2", "Loop 1", "Loop 2"]
    + (1...8).map { "ADAT \($0)" }
  private let clarett = InputDevice(device: "Clarett 8Pre", uid: "clarett", channels: CalibrationPanelModelTests.clarettChannels)
  private let es8 = InputDevice(device: "ES-8", uid: "es8", channels: ["In 1", "In 2", "In 3", "In 4"])

  /// A Voice instance with voice 1 on ES-8 out 1, the bridge running on the Clarett, the panel open on voice 1.
  private func snapshot(phase: CalibrationPhase = .idle, listen: ListenStatus? = nil, sweep: SweepStatus? = nil,
                        result: CalibrationResultStatus? = nil, error: String? = nil, asking: Bool = false) -> Snapshot {
    var s = Snapshot()
    s.instanceId = 4
    s.instance.role = "voice"
    s.instance.label = "Bass"
    s.instance.voice.voices = 2
    s.instance.voice.slots[0].pitchPort = "es8.out1"
    s.bridge.state = .running
    s.bridge.device = "Clarett 8Pre"
    s.useMigratedStudio()   // schema 7: the ports' labels
    s.calibration = CalibrationStatus(voice: 1, phase: phase, asking: asking, inputs: [es8, clarett], listen: listen,
                                      sweep: sweep, result: result, error: error)
    return s
  }

  private func listening(_ state: String, hz: Double = 261.6) -> ListenStatus {
    ListenStatus(uid: "clarett", channel: 13, level: 0.3, peaks: (1...20).map { $0 == 13 ? 0.5 : $0 == 1 ? 0.1 : 0 },
                 hz: hz, clarity: 0.97, state: state)
  }

  func testTitlesChoicesAndTheDefaultInput() {
    let m = CalibrationPanelModel(snapshot: snapshot(), lastUsed: nil, silentFor: 0)
    XCTAssertEqual(m.stage, .idle)
    XCTAssertEqual(m.title, "Calibrate voice 1 (ES-8 out 1)")
    XCTAssertEqual(m.patchHint, "ES-8 out 1 → oscillator 1 V/oct; oscillator out → ES-8 in 1, or any input")
    // v9.12: the channels the studio's inputs map first ("Studio inputs": the migrated studio's ES-8 over ADAT, ins 13-16,
    // its device recorded without a UID and found by the name rule), then every other channel as before.
    XCTAssertEqual(m.studioChoices.map(\.title), (1...4).map { "ES-8 in \($0) · Clarett 8Pre › ADAT \($0)" })
    XCTAssertEqual(m.otherChoices.map(\.title), ["ES-8 › In 1", "ES-8 › In 2", "ES-8 › In 3", "ES-8 › In 4"]
                                                 + Self.clarettChannels.filter { !["ADAT 1", "ADAT 2", "ADAT 3", "ADAT 4"].contains($0) }
                                                   .map { "Clarett 8Pre › \($0)" })
    XCTAssertEqual(m.choices.map(\.id), (m.studioChoices + m.otherChoices).map(\.id))
    XCTAssertEqual(m.choices[0].title, "ES-8 in 1 · Clarett 8Pre › ADAT 1")
    XCTAssertEqual(m.choices[0].input, ListenInput(uid: "clarett", channel: 13), "ES-8 in 1 over ADAT")
    XCTAssertEqual(m.choices[0].input.port, "es8.in1")
    XCTAssertEqual(m.defaultInput, ListenInput(uid: "clarett", channel: 1),
                   "the output device's first input (Input 1: the checklist picks ADAT 1)")
    XCTAssertEqual(CalibrationPanelModel(snapshot: snapshot(), lastUsed: ListenInput(uid: "es8", channel: 2),
                                         silentFor: 0).defaultInput,
                   ListenInput(uid: "es8", channel: 2), "the last used input wins")
    XCTAssertEqual(CalibrationPanelModel(snapshot: snapshot(), lastUsed: ListenInput(uid: "es8", channel: 9),
                                         silentFor: 0).defaultInput,
                   ListenInput(uid: "clarett", channel: 1), "a last used channel the device lacks is ignored")
    var other = snapshot()
    other.bridge.device = "MacBook Pro Speakers"
    XCTAssertEqual(CalibrationPanelModel(snapshot: other, lastUsed: nil, silentFor: 0).defaultInput,
                   ListenInput(uid: "es8", channel: 1), "else the first input")
    XCTAssertTrue(m.listenEnabled(for: m.defaultInput))
    XCTAssertFalse(m.canStart)
    XCTAssertEqual(m.listenButtonTitle, "Start listening")
    var closed = Snapshot()
    closed.calibration = CalibrationStatus()
    XCTAssertEqual(CalibrationPanelModel(snapshot: closed, lastUsed: nil, silentFor: 0).stage, .closed)
  }

  func testTheListenLineAndStart() {
    let steady = CalibrationPanelModel(snapshot: snapshot(phase: .listen, listen: listening("steady")), lastUsed: nil,
                                       silentFor: 0)
    XCTAssertEqual(steady.stage, .listening)
    XCTAssertEqual(steady.listenLine, PanelLine(text: "hearing 261.6 Hz, steady", tone: .normal))
    XCTAssertTrue(steady.canStart)
    XCTAssertNil(steady.startCaption)
    XCTAssertEqual(steady.listening, ListenInput(uid: "clarett", channel: 13))
    XCTAssertEqual(steady.defaultInput, ListenInput(uid: "clarett", channel: 13))
    XCTAssertFalse(steady.listenEnabled(for: ListenInput(uid: "clarett", channel: 13)), "already listening there")
    XCTAssertTrue(steady.listenEnabled(for: ListenInput(uid: "es8", channel: 1)), "moving needs no prompt")
    XCTAssertEqual(steady.meters.count, 20)
    XCTAssertEqual(steady.meters[0], ChannelMeter(channel: 1, name: "Input 1", peak: 0.1, chosen: false))
    XCTAssertEqual(steady.meters[11], ChannelMeter(channel: 12, name: "Loop 2", peak: 0, chosen: false))
    XCTAssertEqual(steady.meters[12], ChannelMeter(channel: 13, name: "ADAT 1", peak: 0.5, chosen: true))
    let es8 = CalibrationPanelModel(
      snapshot: snapshot(phase: .listen, listen: ListenStatus(uid: "es8", channel: 1, level: 0.2, peaks: [0.2, -1, 0.3, 0.4],
                                                              hz: 261.6, clarity: 0.97, state: "steady")),
      lastUsed: nil, silentFor: 0)
    XCTAssertEqual(es8.meters[1], ChannelMeter(channel: 2, name: "In 2", peak: nil, chosen: false),
                   "-1: a channel the capture does not meter (its stream switched off)")

    let clip = CalibrationPanelModel(snapshot: snapshot(phase: .listen, listen: listening("clipping")), lastUsed: nil,
                                     silentFor: 0)
    XCTAssertEqual(clip.listenLine, PanelLine(text: "clipping, lower the level or input gain", tone: .warning))
    XCTAssertTrue(clip.canStart, "design §8: a clipping sweep is allowed and flagged")

    let unsteady = CalibrationPanelModel(snapshot: snapshot(phase: .listen, listen: listening("unsteady")),
                                         lastUsed: nil, silentFor: 0)
    XCTAssertEqual(unsteady.listenLine?.text, "Not a steady tone: one oscillator only, no FM, no sync")
    XCTAssertFalse(unsteady.canStart)
    XCTAssertEqual(unsteady.startCaption, "Start needs a steady tone")

    let silent = CalibrationPanelModel(snapshot: snapshot(phase: .listen, listen: listening("silent")), lastUsed: nil,
                                       silentFor: 0.5)
    XCTAssertEqual(silent.listenLine, PanelLine(text: "silent", tone: .secondary))
    let longSilent = CalibrationPanelModel(snapshot: snapshot(phase: .listen, listen: listening("silent")),
                                           lastUsed: nil, silentFor: 1)
    XCTAssertEqual(longSilent.listenLine, PanelLine(
      text: "No signal on Clarett 8Pre ADAT 1. Check the cable into ES-8 in 1 and the oscillator's output; tap before any VCA.",
      tone: .error))
    XCTAssertFalse(longSilent.canStart)

    let asking = CalibrationPanelModel(snapshot: snapshot(asking: true), lastUsed: nil, silentFor: 0)
    XCTAssertEqual(asking.stage, .asking)
    XCTAssertEqual(asking.listenLine?.text, "Waiting for the microphone permission…")
    XCTAssertFalse(asking.listenEnabled(for: asking.defaultInput))
  }

  func testErrorsAndRetry() {
    let denied = CalibrationPanelModel(snapshot: snapshot(error: "permissionDenied"), lastUsed: nil, silentFor: 0)
    XCTAssertEqual(denied.errorLine?.tone, .error)
    XCTAssertTrue(denied.errorLine?.text.contains("System Settings › Privacy & Security › Microphone") ?? false)
    XCTAssertEqual(denied.listenButtonTitle, "Retry")
    XCTAssertTrue(denied.listenEnabled(for: denied.defaultInput))
    // The plug-in ends the run on a denial (the one abort path): the panel is aborted, and Retry takes the voice again.
    let deniedRun = CalibrationPanelModel(snapshot: snapshot(phase: .aborted, error: "permissionDenied"), lastUsed: nil,
                                          silentFor: 0)
    XCTAssertEqual(deniedRun.stage, .aborted)
    XCTAssertEqual(deniedRun.listenButtonTitle, "Retry")
    XCTAssertTrue(deniedRun.listenEnabled(for: deniedRun.defaultInput))
    var failed = snapshot(phase: .listen, listen: listening("steady"), error: "captureFailed")
    failed.calibration.errorDetail = "the device is hogged"
    let f = CalibrationPanelModel(snapshot: failed, lastUsed: nil, silentFor: 0)
    XCTAssertEqual(f.errorLine?.text, "Cannot listen on Clarett 8Pre ADAT 1: the device is hogged.")
    XCTAssertTrue(f.listenEnabled(for: ListenInput(uid: "clarett", channel: 13)), "Retry on the same input")
    let aborted = CalibrationPanelModel(snapshot: snapshot(phase: .aborted, error: "portLost"), lastUsed: nil,
                                        silentFor: 0)
    XCTAssertEqual(aborted.stage, .aborted)
    XCTAssertEqual(aborted.errorLine?.text, "Voice 1's pitch port changed or was lost; nothing was written.")
    XCTAssertEqual(aborted.listenButtonTitle, "Start listening")
    XCTAssertTrue(aborted.listenEnabled(for: aborted.defaultInput), "listening again takes the hold and the mute again")
    let cancelled = CalibrationPanelModel(snapshot: snapshot(phase: .aborted, error: "cancelled"), lastUsed: nil,
                                          silentFor: 0)
    XCTAssertEqual(cancelled.stage, .aborted)
    XCTAssertEqual(cancelled.errorLine?.text, "Cancelled.")
    XCTAssertTrue(cancelled.listenEnabled(for: cancelled.defaultInput))
    XCTAssertFalse(cancelled.canStart)
    XCTAssertFalse(cancelled.canCancel)
    XCTAssertEqual(CalibrationText.error("suspended", detail: nil, voice: 1, port: "p", input: "x"),
                   "RackBridge was deactivated or bypassed; nothing was written.")
    XCTAssertEqual(CalibrationText.error("unsupportedRate", detail: nil, voice: 1, port: "p", input: "ES-8 In 1"),
                   "ES-8 In 1 runs at a sample rate the calibrator does not take (44.1 to 96 kHz); nothing was written.")
    XCTAssertEqual(CalibrationText.error("drifting", detail: nil, voice: 1, port: "ES-8 out 1", input: "x"),
                   "Oscillator drifting, let it warm up.")
    XCTAssertEqual(CalibrationText.error("renderedOffline", detail: nil, voice: 1, port: "p", input: "x"),
                   "Live rendered offline (an export or a freeze); nothing was written.")
    XCTAssertEqual(CalibrationText.error("timelineLost", detail: nil, voice: 1, port: "p", input: "x"),
                   "Live's timing was lost (its device stopped or dropped out); nothing was written.")
    XCTAssertEqual(CalibrationText.error("driftReference", detail: nil, voice: 1, port: "p", input: "x"),
                   "The reference step could not be measured twice in a row, so the drift is unknown; nothing was written.")
    XCTAssertEqual(CalibrationText.error("stateLoaded", detail: nil, voice: 1, port: "p", input: "x"),
                   "A preset or the set was loaded; nothing was written.")
    XCTAssertEqual(CalibrationText.error("voicesChanged", detail: nil, voice: 1, port: "p", input: "x"),
                   "The voices changed; nothing was written.")
    XCTAssertEqual(CalibrationText.error("somethingNew", detail: nil, voice: 1, port: "p", input: "x"), "somethingNew")
  }

  /// HandleCommand's re-listen on an aborted panel runs TakeCalibration, which applies openRefusal: Start listening
  /// needs `VoiceCalibration.button` enabled, and says why when it is not.
  func testAnAbortedPanelListensOnlyWhereTheVoiceButtonAllows() {
    func model(_ edit: (inout Snapshot) -> Void) -> CalibrationPanelModel {
      var s = snapshot(phase: .aborted, error: "portLost")
      edit(&s)
      return CalibrationPanelModel(snapshot: s, lastUsed: nil, silentFor: 0)
    }
    let ok = model { _ in }
    XCTAssertTrue(ok.listenEnabled(for: ok.defaultInput))
    XCTAssertNil(ok.listenCaption)
    let stopped = model { $0.bridge.state = .stopped }
    XCTAssertFalse(stopped.listenEnabled(for: stopped.defaultInput))
    XCTAssertEqual(stopped.listenCaption, "bridge stopped")
    let role = model { $0.instance.role = "cv" }
    XCTAssertFalse(role.listenEnabled(for: role.defaultInput))
    XCTAssertEqual(role.listenCaption, "the role is not Voice")
    let noPitch = model { $0.instance.voice.slots[0].pitchPort = nil }
    XCTAssertFalse(noPitch.listenEnabled(for: noPitch.defaultInput))
    XCTAssertEqual(noPitch.listenCaption, "set a pitch port first")
    let claim = model { $0.portErrors["pitch1"] = "taken by CV (cv1)" }
    XCTAssertFalse(claim.listenEnabled(for: claim.defaultInput))
    let foreign = model { $0.calibration.holder = CalibrationHolder(instanceId: 9, voice: 2, label: "Lead") }
    XCTAssertFalse(foreign.listenEnabled(for: foreign.defaultInput))
    XCTAssertEqual(foreign.listenCaption, "voice 2 of 'Lead' is calibrating")
    let ours = model { $0.calibration.holder = CalibrationHolder(instanceId: 4, voice: 1, label: "Bass") }
    XCTAssertTrue(ours.listenEnabled(for: ours.defaultInput), "our own hold")
    // The caption belongs to the aborted panel's Start listening only.
    var s = snapshot(phase: .listen, listen: listening("steady"))
    s.bridge.state = .stopped
    XCTAssertNil(CalibrationPanelModel(snapshot: s, lastUsed: nil, silentFor: 0).listenCaption)
  }

  /// A snapshot can show the calibrator's own abort ("aborted", no reason) before the plug-in's hop has run; the
  /// plug-in still refuses a listen then ("a sweep is running or waiting to be saved"). Likewise a phase the editor
  /// does not know.
  func testAPanelNotYetAbortedByThePlugInDoesNotListen() {
    let transient = CalibrationPanelModel(snapshot: snapshot(phase: .aborted), lastUsed: nil, silentFor: 0)
    XCTAssertEqual(transient.stage, .aborted)
    XCTAssertFalse(transient.listenEnabled(for: transient.defaultInput))
    XCTAssertNil(transient.listenCaption)
    let unknown = CalibrationPanelModel(snapshot: snapshot(phase: .unknown), lastUsed: nil, silentFor: 0)
    XCTAssertFalse(unknown.listenEnabled(for: unknown.defaultInput))
  }

  func testTheSweep() {
    let points = [CurvePoint(volts: -4, cents: -12.5), CurvePoint(volts: 0.25, cents: 4)]
    let m = CalibrationPanelModel(
      snapshot: snapshot(phase: .fine, listen: listening("steady"),
                         sweep: SweepStatus(step: 37, of: 131, volts: 0.25, hz: 329.6, points: points, drift: -0.75)),
      lastUsed: nil, silentFor: 0)
    XCTAssertEqual(m.stage, .sweeping)
    XCTAssertEqual(m.progressLine, "step 37 of 131, +0.25 V, 329.6 Hz")
    XCTAssertEqual(m.driftLine, "drift so far 0.8 cents")
    XCTAssertEqual(m.curve, points)
    XCTAssertTrue(m.canCancel)
    XCTAssertFalse(m.canStart)
    XCTAssertFalse(m.listenEnabled(for: ListenInput(uid: "es8", channel: 1)))
    let scout = CalibrationPanelModel(
      snapshot: snapshot(phase: .scout, sweep: SweepStatus(step: 3, of: 12, volts: -2, hz: 65.4, points: [], drift: 0)),
      lastUsed: nil, silentFor: 0)
    XCTAssertEqual(scout.progressLine, "scouting, step 3 of 12, \u{2212}2.00 V, 65.4 Hz")
    // C22: the fine pass's step 0 still carries the scout's last reading; only the count shows.
    let fineStart = CalibrationPanelModel(
      snapshot: snapshot(phase: .fine, sweep: SweepStatus(step: 0, of: 97, volts: 0, hz: 6727.5, points: [], drift: 0)),
      lastUsed: nil, silentFor: 0)
    XCTAssertEqual(fineStart.progressLine, "step 0 of 97")
  }

  /// The Listen block (picker, lines, meters) shows where it is used; while sweeping and at the result one line
  /// stands for it, so the stage's own content (progress, Cancel, Save) sits at the top of the panel.
  func testTheListenBlockShowsOnlyWhereItIsUsed() {
    func model(_ s: Snapshot) -> CalibrationPanelModel { CalibrationPanelModel(snapshot: s, lastUsed: nil, silentFor: 0) }
    for s in [snapshot(), snapshot(asking: true), snapshot(phase: .listen, listen: listening("steady")),
              snapshot(phase: .aborted, error: "cancelled")] {
      XCTAssertTrue(model(s).showsListen, "\(model(s).stage)")
    }
    let sweep = SweepStatus(step: 37, of: 131, volts: 0.25, hz: 329.6, points: [], drift: 0)
    let sweeping = model(snapshot(phase: .fine, listen: listening("steady"), sweep: sweep))
    XCTAssertFalse(sweeping.showsListen)
    XCTAssertEqual(sweeping.listenSummary, "Listening on ES-8 in 1 · Clarett 8Pre › ADAT 1", "v9.12: by its studio port")
    let result = model(snapshot(phase: .result, result: CalibrationResultStatus()))
    XCTAssertFalse(result.showsListen)
    XCTAssertNil(result.listenSummary, "nothing listened")
  }

  /// The unsaved-measurement line shows only while a result waits for Save.
  func testUnsavedNote() {
    let r = CalibrationResultStatus(firstNote: 12, lastNote: 120, worstCents: 1.75, driftCents: 2, trackedLo: -3,
                                    trackedHi: 6, absent: [], warnings: [])
    let result = CalibrationPanelModel(snapshot: snapshot(phase: .result, result: r), lastUsed: nil, silentFor: 0)
    XCTAssertEqual(result.unsavedNote, "Not saved yet: Back discards this measurement.")
    for phase in [CalibrationPhase.listen, .aborted] {
      let m = CalibrationPanelModel(snapshot: snapshot(phase: phase), lastUsed: nil, silentFor: 0)
      XCTAssertNil(m.unsavedNote, "\(phase)")
    }
  }

  func testTheResult() {
    let r = CalibrationResultStatus(firstNote: 12, lastNote: 120, worstCents: 1.75, driftCents: 2, trackedLo: -3,
                                    trackedHi: 6, absent: [AbsentNoteStatus(note: 116, reason: "octaveJump", volts: 6.92),
                                                           AbsentNoteStatus(note: 30, reason: "unstable", volts: -2.5)],
                                    warnings: ["drift", "clipping"])
    let m = CalibrationPanelModel(snapshot: snapshot(phase: .result, result: r), lastUsed: nil, silentFor: 0)
    XCTAssertEqual(m.stage, .result)
    XCTAssertEqual(m.resultLines, [
      "Calibrated notes 12–120 (C0–C9), worst residual 1.8 cents, drift 2 cents, 2 notes absent (octave jump at +6.92 V, unstable at \u{2212}2.50 V)",
      "tracks from \u{2212}3 V to +6 V",
    ])
    XCTAssertEqual(m.warnings, ["The oscillator drifted more than 10 cents during the run.",
                                "The input clipped; lower the level or the input gain."])
    XCTAssertTrue(m.canSave)
    XCTAssertEqual(m.saveAndUseTitle, "Save and use on voice 1")
    XCTAssertFalse(m.canCancel)
    var one = r
    one.absent = [r.absent[0]]
    XCTAssertTrue(CalibrationText.resultSummary(one).hasSuffix("1 note absent (octave jump at +6.92 V)"))
    one.absent = []
    XCTAssertEqual(CalibrationText.resultSummary(one), "Calibrated notes 12–120 (C0–C9), worst residual 1.8 cents, drift 2 cents")
    one.absent = Array(repeating: r.absent[1], count: 4)
    XCTAssertTrue(CalibrationText.resultSummary(one).hasSuffix("4 notes absent (unstable at \u{2212}2.50 V, unstable at \u{2212}2.50 V, unstable at \u{2212}2.50 V, …)"))
  }

  func testNoteNamesAndVolts() {
    XCTAssertEqual(CalibrationText.noteName(12), "C0")
    XCTAssertEqual(CalibrationText.noteName(60), "C4")
    XCTAssertEqual(CalibrationText.noteName(61), "C#4")
    XCTAssertEqual(CalibrationText.noteName(120), "C9")
    XCTAssertEqual(CalibrationText.noteName(0), "C-1")
    XCTAssertEqual(CalibrationText.volts(0.25), "+0.25 V")
    XCTAssertEqual(CalibrationText.volts(-0.001), "0.00 V")
    XCTAssertEqual(CalibrationText.shortVolts(6.5), "+6.5 V")
    XCTAssertEqual(CalibrationText.shortVolts(0), "0 V")
  }

  func testSettings() {
    let day = DateComponents(calendar: Calendar(identifier: .gregorian), timeZone: TimeZone(identifier: "UTC"),
                             year: 2026, month: 10, day: 29, hour: 12).date!
    var utc = Calendar(identifier: .gregorian)
    utc.timeZone = TimeZone(identifier: "UTC")!
    XCTAssertEqual(CalibrationSettings.defaultName(label: "Bass", voice: 1, date: day, calendar: utc), "Bass voice 1 2026-10-29")
    XCTAssertEqual(CalibrationSettings.defaultName(label: ".a/b", voice: 2, date: day, calendar: utc), "a-b voice 2 2026-10-29")
    let long = CalibrationSettings.defaultName(label: String(repeating: "é", count: 40), voice: 1, date: day, calendar: utc)
    XCTAssertLessThanOrEqual(long.utf8.count, 64)
    XCTAssertTrue(CalibrationSettings.validName(long))
    for bad in ["", ".x", " x", "x ", "a/b", "a\tb", String(repeating: "x", count: 65)] {
      XCTAssertFalse(CalibrationSettings.validName(bad), bad)
    }
    XCTAssertTrue(CalibrationSettings.validName(String(repeating: "x", count: 64)))
    XCTAssertNil(CalibrationSettings.problem(name: "VCO", a4: 440, lo: -4, hi: 7.5, library: []))
    XCTAssertNil(CalibrationSettings.nameProblem("VCO", library: ["Old"]))
    XCTAssertEqual(CalibrationSettings.nameProblem("VCO", library: ["VCO"]), "A table named \"VCO\" exists")
    XCTAssertEqual(CalibrationSettings.nameProblem("a/b", library: []),
                   "Name: 1–64 bytes, no \"/\", not starting with a dot")
    // Blanks at either end are trimmed for the checks (C24: a trailing space disabled Save), not refused.
    XCTAssertEqual(CalibrationSettings.trimmedName("  VCO-2RM osc 1 \t"), "VCO-2RM osc 1")
    XCTAssertEqual(CalibrationSettings.trimmedName("VCO  2"), "VCO  2", "inner blanks stay")
    XCTAssertNil(CalibrationSettings.nameProblem("VCO ", library: ["Old"]))
    XCTAssertNil(CalibrationSettings.nameProblem(" VCO", library: ["Old"]))
    XCTAssertEqual(CalibrationSettings.nameProblem("VCO ", library: ["VCO"]), "A table named \"VCO\" exists")
    XCTAssertNotNil(CalibrationSettings.nameProblem("   ", library: []))
    XCTAssertNotNil(CalibrationSettings.nameProblem(" .x", library: []))
    XCTAssertNil(CalibrationSettings.problem(name: "Bass voice 1 2026-10-29 ", a4: 440, lo: -4, hi: 7.5, library: []))
    XCTAssertEqual(CalibrationSettings.problem(name: "VCO", a4: 440, lo: -4, hi: 7.5, library: ["VCO"]),
                   "A table named \"VCO\" exists")
    XCTAssertEqual(CalibrationSettings.problem(name: "VCO", a4: 414.9, lo: -4, hi: 7.5, library: []), "A4 must be 415–466 Hz")
    XCTAssertEqual(CalibrationSettings.problem(name: "VCO", a4: nil, lo: -4, hi: 7.5, library: []), "A4 must be 415–466 Hz")
    XCTAssertEqual(CalibrationSettings.problem(name: "VCO", a4: 440, lo: nil, hi: 7.5, library: []), "The range needs two numbers")
    XCTAssertEqual(CalibrationSettings.problem(name: "VCO", a4: 440, lo: 9.5, hi: 12, library: []),
                   "The range must span at least 2 V (within ±9 V)", "both clamp to 9 V")
    XCTAssertEqual(CalibrationSettings.problem(name: "VCO", a4: 440, lo: 2, hi: 3.5, library: []),
                   "The range must span at least 2 V (within ±9 V)", "three scout steps at least")
    XCTAssertNil(CalibrationSettings.problem(name: "VCO", a4: 440, lo: 2, hi: 4, library: []))
    XCTAssertNil(CalibrationSettings.problem(name: "VCO", a4: 440, lo: -12, hi: 12, library: []), "clamped to ±9 V")
    XCTAssertEqual(CalibrationSettings.clampedVolts(12), 9)
    XCTAssertEqual(CalibrationSettings.clampedVolts(.nan), 0)
  }

  func testTheDraftsAreFilledOncePerPanel() {
    var utc = Calendar(identifier: .gregorian)
    utc.timeZone = TimeZone(identifier: "UTC")!
    let day = DateComponents(calendar: utc, year: 2026, month: 10, day: 29, hour: 12).date!
    let listening = CalibrationPanelModel(snapshot: snapshot(phase: .listen, listen: listening("steady")), lastUsed: nil,
                                          silentFor: 0)
    var d = CalibrationDrafts()
    d.follow(listening, label: "Bass", date: day, calendar: utc)
    XCTAssertEqual(d.voice, 1)
    XCTAssertEqual(d.name, "Bass voice 1 2026-10-29")
    XCTAssertEqual(d.selection, "clarett#13", "the input listened on")
    XCTAssertEqual([d.a4, d.lo, d.hi], ["440", "-4", "7.5"])
    d.name = "VCO-6 green"
    d.lo = "-3"
    d.selection = "es8#2"
    d.follow(listening, label: "Bass", date: day, calendar: utc)
    let sweeping = CalibrationPanelModel(
      snapshot: snapshot(phase: .fine, sweep: SweepStatus(step: 1, of: 9, volts: 0, hz: 100, points: [], drift: 0)),
      lastUsed: nil, silentFor: 0)
    d.follow(sweeping, label: "Bass", date: day, calendar: utc)
    let aborted = CalibrationPanelModel(snapshot: snapshot(phase: .aborted, error: "cancelled"), lastUsed: nil, silentFor: 0)
    d.follow(aborted, label: "Bass", date: day, calendar: utc)
    XCTAssertEqual(d.name, "VCO-6 green", "the same panel: a snapshot, a stage change or an abort keeps the edits")
    XCTAssertEqual(d.lo, "-3")
    XCTAssertEqual(d.selection, "es8#2")
    var closed = Snapshot()
    closed.calibration = CalibrationStatus()
    d.follow(CalibrationPanelModel(snapshot: closed, lastUsed: nil, silentFor: 0), label: "Bass", date: day, calendar: utc)
    XCTAssertNil(d.voice)
    d.follow(listening, label: "Bass", date: day, calendar: utc)
    XCTAssertEqual(d.name, "Bass voice 1 2026-10-29", "a panel opened again starts from the defaults")
    XCTAssertEqual(d.lo, "-4")
    var voice2 = snapshot()
    voice2.calibration.voice = 2
    voice2.instance.voice.slots[1].pitchPort = "es8.out2"
    d.name = "edited"
    d.follow(CalibrationPanelModel(snapshot: voice2, lastUsed: nil, silentFor: 0), label: "Bass", date: day, calendar: utc)
    XCTAssertEqual(d.name, "Bass voice 2 2026-10-29", "another voice's panel is another panel")
    d.selection = "gone#1"
    d.follow(CalibrationPanelModel(snapshot: voice2, lastUsed: nil, silentFor: 0), label: "Bass", date: day, calendar: utc)
    XCTAssertEqual(d.selection, "clarett#1", "a selection the choices no longer hold falls back to the default")
  }

  func testTheCurveScale() {
    let s = CurveScale(points: [CurvePoint(volts: -4, cents: -10), CurvePoint(volts: 6, cents: 30)])
    XCTAssertEqual(s.volts, -4...6)
    XCTAssertEqual(s.cents.lowerBound, -14, accuracy: 1e-9)
    XCTAssertEqual(s.cents.upperBound, 34, accuracy: 1e-9)
    XCTAssertEqual(s.x(1), 0.5, accuracy: 1e-9)
    XCTAssertEqual(s.y(10), 0.5, accuracy: 1e-9)
    let flat = CurveScale(points: [CurvePoint(volts: 0, cents: 2), CurvePoint(volts: 0.5, cents: 2)])
    XCTAssertEqual(flat.cents, -3...7, "a flat curve gets ±5 cents")
    XCTAssertEqual(flat.volts, -0.25...0.75, "at least 1 V wide")
    let empty = CurveScale(points: [], volts: -4...7.5)
    XCTAssertEqual(empty.volts, -4...7.5)
    XCTAssertEqual(empty.cents, -5...5)
  }

  /// A successful retry of an unstable step is appended after the higher steps: the curve is drawn in volts order.
  func testTheCurveIsDrawnInVoltsOrder() {
    let acquired = [CurvePoint(volts: -4, cents: 1), CurvePoint(volts: -3, cents: 2), CurvePoint(volts: 6, cents: 9),
                    CurvePoint(volts: 7, cents: 12), CurvePoint(volts: -2, cents: 3)]   // -2 V: the retry
    XCTAssertEqual(CurveScale.drawingOrder(acquired).map(\.volts), [-4, -3, -2, 6, 7])
    XCTAssertEqual(CurveScale.drawingOrder([]), [])
  }

  /// The sweep's volts axis is the run's range (the drafts Start sent, clamped as Start clamps them), widened only to
  /// take in a point outside it; nil (fit to the points) when a draft does not read as a range.
  func testTheSweepAxisIsTheRunsRange() {
    let one = [CurvePoint(volts: -4, cents: 0)]
    XCTAssertEqual(CurveScale.sweepVolts(lo: "-4", hi: "7.5", points: one), -4...7.5)
    XCTAssertEqual(CurveScale.sweepVolts(lo: "-12", hi: "7.5", points: one), -9...7.5, "clamped to ±9 V")
    XCTAssertEqual(CurveScale.sweepVolts(lo: "-2", hi: "7.5", points: one), -4...7.5, "a point outside widens it")
    XCTAssertNil(CurveScale.sweepVolts(lo: "x", hi: "7.5", points: one))
    XCTAssertNil(CurveScale.sweepVolts(lo: "8", hi: "7.5", points: one))
  }

  /// Gate F #11: a voice whose pitch is on an ESX-8CV output (12-bit, Cv12) cannot be calibrated: the button is off with
  /// the engine's own reason (openRefusal), before the user clicks; the Calibrate page's entry says the same.
  func testCalibrateIsOffWithTheReasonForATwelveBitPitchPort() {
    var s = snapshot()
    s.calibration = CalibrationStatus()
    var cv = StudioPort()
    cv.name = "esx8cv.out3"
    cv.label = "ESX-8CV out 3"
    cv.kind = "cv12"
    cv.module = "esx8cv"
    s.studio.ports.append(cv)
    s.instance.voice.slots[0].pitchPort = "esx8cv.out3"
    let off = VoiceCalibration.Button(enabled: false, caption: "esx8cv.out3 is a 12-bit output: it cannot be calibrated")
    XCTAssertEqual(VoiceCalibration.button(s, voice: 1), off)
    XCTAssertEqual(VoiceCalibration.entries(s).first?.button, off)
    // openRefusal's order: an unclaimed pitch port says so first; another voice's sweep comes after the Cv12 refusal.
    s.portErrors["pitch1"] = "taken by CV (cv1)"
    XCTAssertEqual(VoiceCalibration.button(s, voice: 1).caption, "set a pitch port first")
    s.portErrors = [:]
    s.instance.voice.slots[1].pitchPort = "es8.out3"
    s.calibration.voice = 2
    s.calibration.phase = .fine
    XCTAssertEqual(VoiceCalibration.button(s, voice: 1), off)
    // A level port calibrates as before.
    s.calibration = CalibrationStatus()
    s.instance.voice.slots[0].pitchPort = "es8.out1"
    XCTAssertTrue(VoiceCalibration.button(s, voice: 1).enabled)
  }

  func testTheVoiceRowButtonAndNote() {
    var s = snapshot()
    s.calibration = CalibrationStatus()
    XCTAssertEqual(VoiceCalibration.button(s, voice: 1), VoiceCalibration.Button(enabled: true, caption: nil))
    XCTAssertEqual(VoiceCalibration.button(s, voice: 2).caption, "set a pitch port first")
    s.portErrors["pitch1"] = "taken by CV (cv1)"
    XCTAssertEqual(VoiceCalibration.button(s, voice: 1).caption, "set a pitch port first", "chosen but not claimed")
    s.portErrors = [:]
    s.bridge.state = .stopped
    XCTAssertEqual(VoiceCalibration.button(s, voice: 1).caption, "bridge stopped")
    s.bridge.state = .running
    s.calibration.holder = CalibrationHolder(instanceId: 9, voice: 2, label: "Bass")
    XCTAssertEqual(VoiceCalibration.button(s, voice: 1), VoiceCalibration.Button(enabled: false, caption: "voice 2 of 'Bass' is calibrating"))
    s.calibration.holder = CalibrationHolder(instanceId: 4, voice: 1, label: "Bass")
    XCTAssertTrue(VoiceCalibration.button(s, voice: 1).enabled, "our own hold")
    s.instance.voice.slots[1].pitchPort = "es8.out3"
    s.calibration.voice = 1
    s.calibration.phase = .fine
    XCTAssertEqual(VoiceCalibration.button(s, voice: 2).caption, "voice 1 is calibrating")
    XCTAssertEqual(VoiceCalibration.button(s, voice: 1).caption, "voice 1 is calibrating",
                   "openRefusal refuses the swept voice too")
    s.calibration.phase = .idle
    XCTAssertEqual(VoiceCalibration.button(s, voice: 3).caption, "voice 3 is not active")
    s.instance.role = "cv"
    XCTAssertEqual(VoiceCalibration.button(s, voice: 1).caption, "the role is not Voice")
    s.instance.role = "voice"
    s.instanceId = 0
    XCTAssertEqual(VoiceCalibration.button(s, voice: 1).caption, "no instance slot")

    XCTAssertNil(VoiceCalibration.tableOutputNote(VoiceSlot(pitchPort: "es8.out1", gatePort: nil, table: "T", tableOutput: "es8.out1")))
    XCTAssertNil(VoiceCalibration.tableOutputNote(VoiceSlot(pitchPort: "es8.out1", gatePort: nil, table: "T", tableOutput: nil)))
    XCTAssertEqual(VoiceCalibration.tableOutputNote(VoiceSlot(pitchPort: "es8.out1", gatePort: nil, table: "T", tableOutput: "es8.out3"),
                                                    ports: s.studio.ports),
                   "This table was measured on ES-8 out 3; on ES-8 out 1 it is off by the difference between the two outputs (up to half a semitone).")
  }

  /// The Calibrate page lists the active voices with the Voice row's Calibrate… rules while no panel is open.
  func testTheCalibratePageEntries() {
    var s = snapshot()
    s.calibration = CalibrationStatus()
    XCTAssertEqual(VoiceCalibration.entries(s), [
      VoiceCalibration.Entry(voice: 1, title: "Voice 1 (ES-8 out 1)", button: VoiceCalibration.Button(enabled: true, caption: nil)),
      VoiceCalibration.Entry(voice: 2, title: "Voice 2 (no pitch port)",
                             button: VoiceCalibration.Button(enabled: false, caption: "set a pitch port first")),
    ])
    s.calibration.holder = CalibrationHolder(instanceId: 9, voice: 2, label: "Lead")
    XCTAssertEqual(VoiceCalibration.entries(s).map(\.button.caption), ["voice 2 of 'Lead' is calibrating", "set a pitch port first"])
    s.calibration.holder = nil
    s.instance.voice.voices = 1
    XCTAssertEqual(VoiceCalibration.entries(s).map(\.voice), [1])
    s.instance.role = "cv"
    XCTAssertEqual(VoiceCalibration.entries(s), [], "only a Voice instance calibrates")
    s.instance.role = "voice"
    s.instanceId = 0
    XCTAssertEqual(VoiceCalibration.entries(s), [])
  }

  func testTheLibraryDetail() throws {
    let s = try Fixture.snapshot(Fixture.calibration)
    let m = LibraryTableModel(try XCTUnwrap(s.calibration.library), ports: s.studio.ports)
    XCTAssertFalse(m.imported)
    XCTAssertEqual(m.lines, ["tracks from \u{2212}3 V to +6 V, worst residual 1.8 cents, drift 2 cents",
                             "measured on ES-8 out 1, 2026-10-29 14:05:09, A4 442 Hz, 1 note absent",
                             "The oscillator drifted more than 10 cents during the run."])
    XCTAssertEqual(m.curve.count, 2)
    let imported = LibraryTableModel(LibraryTableStatus(name: "cwejman_BLD"))
    XCTAssertTrue(imported.imported)
    XCTAssertEqual(imported.lines, ["imported"])
  }

  func testTheLastInputIsRemembered() throws {
    let suite = "RackBridgeTests.\(UUID().uuidString)"
    let defaults = try XCTUnwrap(UserDefaults(suiteName: suite))
    defer { defaults.removePersistentDomain(forName: suite) }
    let memory = ListenInputMemory(defaults: defaults)
    XCTAssertNil(memory.load())
    memory.save(ListenInput(uid: "es8", channel: 2))
    XCTAssertEqual(ListenInputMemory(defaults: defaults).load(), ListenInput(uid: "es8", channel: 2))
    defaults.set("garbage", forKey: ListenInputMemory.key)
    XCTAssertNil(memory.load())
  }

  // MARK: - v9.12 (the owner's scenario of 2026-11-10): the "Listen on" picker marks the studio's module inputs

  /// Topology A: the ES-8 on USB (its own device, recorded by UID), ES-8 ins 1-4 on its channels 1-4.
  private func topologyA(_ s: Snapshot) -> Snapshot {
    var t = s
    t.studio.devices = [StudioDeviceStatus(id: "dev1", uid: "es8", name: "ES-8", status: "running")]
    for i in t.studio.ports.indices where t.studio.ports[i].kind == StudioPort.input {
      t.studio.ports[i].channel = Int(t.studio.ports[i].name.dropFirst("es8.in".count)) ?? 0
    }
    return t
  }

  func testTheStudioInputsComeFirstByTheirPort() {
    let a = CalibrationPanelModel(snapshot: topologyA(snapshot()), lastUsed: nil, silentFor: 0)
    XCTAssertEqual(a.studioChoices.map(\.title), (1...4).map { "ES-8 in \($0) · ES-8 › In \($0)" }, "on the ES-8's own channels")
    XCTAssertEqual(a.studioChoices.first?.input, ListenInput(uid: "es8", channel: 1))
    XCTAssertEqual(a.otherChoices.count, 20, "the Clarett's channels, all of them")
    XCTAssertEqual(a.otherChoices.first?.title, "Clarett 8Pre › Input 1")
    // The pure function by itself: a port without a channel, or on a device the list lacks, maps nothing.
    let choices = [InputChoice(input: ListenInput(uid: "es8", channel: 1), title: "ES-8 › In 1", device: "ES-8")]
    let none = CalibrationPanelModel.listenSections(choices: choices,
                                                    ports: [StudioPort(name: "es8.in1", label: "ES-8 in 1", kind: "input", device: "dev9", channel: 1)],
                                                    devices: [StudioDeviceStatus(id: "dev1", uid: "es8", name: "ES-8")])
    XCTAssertTrue(none.studio.isEmpty)
    XCTAssertEqual(none.other, choices)
  }

  /// A choice made by its studio port follows the port: the ES-8 moved from the Clarett's ADAT to USB (and back), the
  /// next panel starts on the channel the port maps now. A value stored without a port keeps its device and channel.
  func testAStoredPortFollowsTheModuleAcrossALinkChange() throws {
    let adat = snapshot()
    let usb = topologyA(snapshot())
    let picked = CalibrationPanelModel(snapshot: adat, lastUsed: nil, silentFor: 0).studioChoices[0].input
    XCTAssertEqual(picked, ListenInput(uid: "clarett", channel: 13))
    XCTAssertEqual(picked.port, "es8.in1")
    // Stored as the panel stores it (UserDefaults, JSON), read back by the next panel.
    let defaults = UserDefaults(suiteName: "RackBridgeUICoreTests.listen.\(UUID().uuidString)")!
    let memory = ListenInputMemory(defaults: defaults)
    memory.save(picked)
    let onUsb = CalibrationPanelModel(snapshot: usb, lastUsed: memory.load(), silentFor: 0).defaultInput
    XCTAssertEqual(onUsb, ListenInput(uid: "es8", channel: 1), "ES-8 in 1 where it is now")
    XCTAssertEqual(onUsb?.port, "es8.in1")
    memory.save(try XCTUnwrap(onUsb))
    XCTAssertEqual(CalibrationPanelModel(snapshot: adat, lastUsed: memory.load(), silentFor: 0).defaultInput,
                   ListenInput(uid: "clarett", channel: 13), "and back")
    // An older stored value (no `port` key) keeps its device and channel.
    defaults.set(Data(#"{"uid":"clarett","channel":13}"#.utf8), forKey: ListenInputMemory.key)
    let older = try XCTUnwrap(memory.load())
    XCTAssertNil(older.port)
    XCTAssertEqual(CalibrationPanelModel(snapshot: usb, lastUsed: older, silentFor: 0).defaultInput, ListenInput(uid: "clarett", channel: 13))
    // `==`, `hash` and the picker's tag stay by UID and channel.
    XCTAssertEqual(ListenInput(uid: "es8", channel: 1, port: "es8.in1"), ListenInput(uid: "es8", channel: 1))
    XCTAssertEqual(Set([ListenInput(uid: "es8", channel: 1, port: "es8.in1"), ListenInput(uid: "es8", channel: 1)]).count, 1)
    XCTAssertEqual(ListenInput(uid: "es8", channel: 1, port: "es8.in1").id, "es8#1")
  }

  /// Codex item 76: the "Listen on" picker is not a port picker: an AC-coupled input (it hears a VCO's audio, which AC
  /// coupling passes) stays listed and selectable; `listenRefusal` never reads the studio.
  func testAnAcCoupledInputStaysAListenChoice() {
    var s = snapshot()
    let motu = InputDevice(device: "UltraLite-mk5", uid: "MOTU-UID", channels: ["In 1", "In 2"])
    s.calibration.inputs.append(motu)
    s.studio.devices.append(StudioDeviceStatus(id: "dev2", uid: "MOTU-UID", name: "UltraLite-mk5", status: "running"))
    s.studio.ports.append(StudioPort(name: "generic.in1", label: "MOTU in 1", kind: "input", module: "generic", device: "dev2",
                                     channel: 1, voltsFs: 10, available: false, reserved: PortTable.acCoupled))
    let m = CalibrationPanelModel(snapshot: s, lastUsed: nil, silentFor: 0)
    let choice = m.choices.first { $0.input == ListenInput(uid: "MOTU-UID", channel: 1) }
    XCTAssertEqual(choice?.title, "UltraLite-mk5 › In 1", "another device's input: an ordinary choice")
    XCTAssertTrue(m.listenEnabled(for: choice?.input))
    // On the instance's device it is a studio input, marked AC-coupled, still selectable.
    s.instanceDevice = "dev2"
    let onDevice = CalibrationPanelModel(snapshot: s, lastUsed: nil, silentFor: 0)
    XCTAssertEqual(onDevice.studioChoices.map(\.title), ["MOTU in 1 (AC-coupled) · UltraLite-mk5 › In 1"])
    XCTAssertTrue(onDevice.listenEnabled(for: onDevice.studioChoices.first?.input))
  }

  /// Task 17b (Task 17a's sidecar): the table measured on the voice's pitch port at other volts than the port's now.
  func testTheTablesVoltsAgainstThePorts() {
    var s = snapshot()
    s.studio.ports.append(StudioPort(name: "generic.out1", label: "MOTU out 1", kind: "level", module: "generic", device: "dev1",
                                     channel: 21, voltsFs: 8))
    s.instance.voice.slots[0] = VoiceSlot(pitchPort: "generic.out1", table: "VCO", tableOutput: "generic.out1", tableVoltsFs: 8.5)
    XCTAssertEqual(VoiceCalibration.tableVoltsNote(s.instance.voice.slots[0], ports: s.studio.ports),
                   "calibrated at ±8.5 V; the port is now ±8 V: recalibrate")
    XCTAssertEqual(VoiceCalibration.entries(s).first?.note, "calibrated at ±8.5 V; the port is now ±8 V: recalibrate")
    var same = s.instance.voice.slots[0]
    same.tableVoltsFs = 8
    XCTAssertNil(VoiceCalibration.tableVoltsNote(same, ports: s.studio.ports), "the same volts")
    var moved = s.instance.voice.slots[0]
    moved.tableOutput = "es8.out3"
    XCTAssertNil(VoiceCalibration.tableVoltsNote(moved, ports: s.studio.ports), "a table moved to another port: the user's choice")
    var linear = s.instance.voice.slots[0]
    linear.table = ""
    XCTAssertNil(VoiceCalibration.tableVoltsNote(linear, ports: s.studio.ports), "Linear")
    XCTAssertNil(VoiceCalibration.tableVoltsNote(VoiceSlot(pitchPort: "es8.out1", table: "A", tableOutput: "es8.out1"),
                                                 ports: s.studio.ports), "an ES-8 table at 10 V on an ES-8 port")
  }
}
