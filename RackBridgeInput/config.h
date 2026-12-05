#define PLUG_NAME "RackBridge Input"
#define PLUG_MFR "SterlingAlbury"
#define PLUG_VERSION_HEX 0x00000300
#define PLUG_VERSION_STR "0.3.0"
// RackBridge is 'ERJC': a unique id of its own (AU subtype, VST3 class id), the same manufacturer.
#define PLUG_UNIQUE_ID 'RBIn'
#define PLUG_MFR_ID 'Ster'
#define PLUG_URL_STR "https://github.com/fluxxion82/RackBridge"
#define PLUG_EMAIL_STR "2243087+fluxxion82@users.noreply.github.com"
#define PLUG_COPYRIGHT_STR "Copyright 2026 Sterling Albury"
#define PLUG_CLASS_NAME RackBridgeInput

#define BUNDLE_NAME "RackBridgeInput"
#define BUNDLE_MFR "SterlingAlbury"
#define BUNDLE_DOMAIN "com"

#define SHARED_RESOURCES_SUBPATH "RackBridgeInput"

// An audio effect on an audio track whose input is the port's channel (mono): Live hands it one channel or two copies of it.
#define PLUG_CHANNEL_IO "1-1 2-2"

#define PLUG_LATENCY 0
#define PLUG_TYPE 0
#define PLUG_DOES_MIDI_IN 0
#define PLUG_DOES_MIDI_OUT 0
#define PLUG_DOES_MPE 0
// M7 (design §9.2, Decision 41): the state is a chunk: "RBIn", version, {"inputPort": ...}, then the parameters.
#define PLUG_DOES_STATE_CHUNKS 1
#define PLUG_HAS_UI 1
#define PLUG_WIDTH 360
// M7: + the port picker's row. (No trailing comment: iPlug2's parse_config.py reads the value as an int.)
#define PLUG_HEIGHT 306
#define PLUG_FPS 30
#define PLUG_SHARED_RESOURCES 0
#define PLUG_HOST_RESIZE 0

#define AUV2_ENTRY RackBridgeInput_Entry
#define AUV2_ENTRY_STR "RackBridgeInput_Entry"
#define AUV2_FACTORY RackBridgeInput_Factory
#define AUV2_VIEW_CLASS RackBridgeInput_View
#define AUV2_VIEW_CLASS_STR "RackBridgeInput_View"

// AAX and CLAP are not built; the template's values are kept unused.
#define AAX_TYPE_IDS 'IEF1', 'IEF2'
#define AAX_TYPE_IDS_AUDIOSUITE 'IEA1', 'IEA2'
#define AAX_PLUG_MFR_STR "Acme"
#define AAX_PLUG_NAME_STR "RackBridgeInput\nIPEF"
#define AAX_PLUG_CATEGORY_STR "Effect"
#define AAX_DOES_AUDIOSUITE 1

#define VST3_SUBCATEGORY "Fx|Tools"

#define CLAP_MANUAL_URL "https://github.com/fluxxion82/RackBridge"
#define CLAP_SUPPORT_URL "https://github.com/fluxxion82/RackBridge"
#define CLAP_DESCRIPTION "Calibrated volts from an ES-8 input"
#define CLAP_FEATURES "audio-effect"

#define APP_NUM_CHANNELS 2
#define APP_N_VECTOR_WAIT 0
#define APP_MULT 1
#define APP_COPY_AUV3 0
#define APP_SIGNAL_VECTOR_SIZE 64

#define ROBOTO_FN "Roboto-Regular.ttf"
