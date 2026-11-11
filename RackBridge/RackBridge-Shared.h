#ifndef RackBridge_Shared_h
#define RackBridge_Shared_h

// Shared between C++ (ObjC++) and Swift via the bridging header.
// `static`: a plain `const` C global has external linkage, and Swift emits a definition of a bridged
// constant in every Swift object file that uses it, so two Swift files referencing the same constant
// fail to link with a duplicate symbol. `static const` gives each translation unit its own copy.

static const int kNumPresets = 1;

// Host parameters, the union of every role's (iPlug2 fixes them at load; names prefixed so Live's chooser reads well).
// The VST3 wrapper adds its 130 MIDI CC parameters after these (PLUG_DOES_MIDI_IN).
static const NSInteger kParamRate = 0;          // Clock: Rate (enum: 1/4, 1/8, 1/16, 1/32, 24 PPQN, 48 PPQN; default 24 PPQN)
static const NSInteger kParamPulseWidthMs = 1;  // Clock: Pulse width 1..50 ms (default 5)
static const NSInteger kParamOctave = 2;        // Voice: Octave -4..4 (default 0)
static const NSInteger kParamFine = 3;          // Voice: Fine -100..100 cents (default 0)
static const NSInteger kParamBendRange = 4;     // Voice: Bend range 0..24 semitones (default 2)
static const NSInteger kParamCv1 = 5;           // CV 1 .. CV 8: 0..100 % (default 0); kParamCv1 + slot
static const NSInteger kNumParams = 13;

static const NSInteger kNoCtrlTag = -1;

// Message tags of the UI <-> plug-in bridge. Every payload is UTF-8 JSON: a snapshot carries "schema":4, a
// command "schema":1 (the command set grows without a schema change).
// UI -> plug-in
// kMsgTagCommand's "cmd" and its keys (RackBridge.mm HandleCommand; a refused command shows as the snapshot's
// commandError): setLabel {label}, setRole {role}, setPort {signal, port|null}, setVoice {mode?, legato?, voices?,
// velocityRange?, modSource?}, setTable {voice, name}, setCvSlot {slot, range?, slewMs?}, setOutputTrim {out, scale,
// offset}, testLevel {out, volts|null; null disarms whatever output is armed, whatever out says}, importCalibration {path, name}, deleteCalibration {name}, rescanCalibrations,
// openCalibration {voice}, setListenInput {deviceUID, channel}, startCalibration {name, a4, lo, hi}, cancelCalibration,
// saveCalibration {use, name?|null}, closeCalibration, selectCalibration {name|null} (M3: RackBridge.mm, calibration_commands.h),
// addRoute {source, dest, index, mode?, quantize?, on?, amount?, offset?, slewMs?}, editRoute {id, any route field},
// removeRoute {id}, setMixerOutput {out, on}, setInputs {enabled}, requestInputs, startInputTrim {input, reference},
// cancelInputTrim, closeInputTrim (M4: route_commands.h),
// setTrimMs {value}, restart; M7 Task 18 (the Hardware page; setDevice and setEs5 went): checkStudio {serial, studio},
// setStudio {studio, deviceTrimMs?, deviceBufferFrames?, outputTrims?, confirm?}, draftFromMigrated (studio_commands.h).
static const NSInteger kMsgTagCommand = 10;          // {"schema":1,"cmd":<one of the above>, ...}
static const NSInteger kMsgTagRequestSnapshot = 11;  // no payload: asks for a fresh snapshot
// No payload: the editor's root view left its superview or its window. The AUv2 closes the editor on it (it has no
// other close call); VST3 and the APP ignore it (RackBridge::OnMessage).
static const NSInteger kMsgTagEditorDetached = 12;
// plug-in -> UI
static const NSInteger kMsgTagSnapshot = 20;         // {"schema":4, ...}: instance state + bridge status + port table (snapshot_json.h)

#endif /* RackBridge_Shared_h */
