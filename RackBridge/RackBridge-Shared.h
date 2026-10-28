#ifndef RackBridge_Shared_h
#define RackBridge_Shared_h

// Shared between C++ (ObjC++) and Swift via the bridging header.
// `static`: a plain `const` C global has external linkage, and Swift emits a definition of a bridged
// constant in every Swift object file that uses it, so two Swift files referencing the same constant
// fail to link with a duplicate symbol. `static const` gives each translation unit its own copy.

static const int kNumPresets = 1;

// Host parameters (the Clock role's; the VST3 wrapper adds nothing else while PLUG_DOES_MIDI_IN is 0).
static const NSInteger kParamRate = 0;          // enum: 1/4, 1/8, 1/16, 1/32, 24 PPQN, 48 PPQN (default 24 PPQN)
static const NSInteger kParamPulseWidthMs = 1;  // 1..50 ms (default 5)
static const NSInteger kNumParams = 2;

static const NSInteger kNoCtrlTag = -1;

// Message tags of the UI <-> plug-in bridge. Every payload is UTF-8 JSON: a snapshot carries "schema":2, a
// command "schema":1 (the command set grows without a schema change).
// UI -> plug-in
static const NSInteger kMsgTagCommand = 10;          // {"schema":1,"cmd":"setLabel"|"setPort"|"setDevice"|"setTrimMs"|"setEs5"|"restart", ...}
static const NSInteger kMsgTagRequestSnapshot = 11;  // no payload: asks for a fresh snapshot
// plug-in -> UI
static const NSInteger kMsgTagSnapshot = 20;         // {"schema":2, ...}: instance state + bridge status + port table (snapshot_json.h)

#endif /* RackBridge_Shared_h */
