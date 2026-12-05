#define PLUG_NAME "RackBridge"
#define PLUG_MFR "SterlingAlbury"
#define PLUG_VERSION_HEX 0x00000300
#define PLUG_VERSION_STR "0.3.0"
#define PLUG_UNIQUE_ID 'ERJC'
#define PLUG_MFR_ID 'Ster'
#define PLUG_URL_STR "https://github.com/fluxxion82/RackBridge"
#define PLUG_EMAIL_STR "2243087+fluxxion82@users.noreply.github.com"
#define PLUG_COPYRIGHT_STR "Copyright 2026 Sterling Albury"
#define PLUG_CLASS_NAME RackBridge

#define BUNDLE_NAME "RackBridge"
#define BUNDLE_MFR "SterlingAlbury"
#define BUNDLE_DOMAIN "com"

#define SHARED_RESOURCES_SUBPATH "RackBridge"

// No audio input; two (silent) outputs. The hardware output goes through the bridge, not the host.
#define PLUG_CHANNEL_IO "0-2"

#define PLUG_LATENCY 0
#define PLUG_TYPE 1
// MIDI in is on for every format. Live refuses to instantiate an instrument VST3 that has no event input bus
// ("Vst3: plugin has instrument category, but no valid event input bus"), and iPlug2 creates that bus only with
// MIDI in. The AU is a music device ('aumu') and must accept MusicDeviceMIDIEvent anyway (auval's "Test MIDI" fails
// with -4 otherwise). The plug-in drops every message (RackBridge::ProcessMidiMsg); M1 reads only the host
// transport. The price is the VST3 wrapper's 130 extra MIDI CC parameters (128 CCs, channel aftertouch and pitch
// bend on one channel), which are accepted.
#define PLUG_DOES_MIDI_IN 1
#define PLUG_DOES_MIDI_OUT 0
#define PLUG_DOES_MPE 0
#define PLUG_DOES_STATE_CHUNKS 1
#define PLUG_HAS_UI 1
// M6 (review D5): the Voice page has five sections; the minimum stays 420 x 320.
// No comment after the number: iPlug2's parse_config.py reads it as an int.
#define PLUG_WIDTH 600
#define PLUG_HEIGHT 560
#define PLUG_FPS 30
#define PLUG_SHARED_RESOURCES 0
#define PLUG_HOST_RESIZE 1
#define PLUG_MIN_WIDTH 420
#define PLUG_MIN_HEIGHT 320
#define PLUG_MAX_WIDTH 4096
#define PLUG_MAX_HEIGHT 4096

#define AUV2_ENTRY RackBridge_Entry
#define AUV2_ENTRY_STR "RackBridge_Entry"
#define AUV2_FACTORY RackBridge_Factory
#define AUV2_VIEW_CLASS RackBridge_View
#define AUV2_VIEW_CLASS_STR "RackBridge_View"

// AAX is not built; the template's AAX values are kept unused.
#define AAX_TYPE_IDS 'IEF1', 'IEF2'
#define AAX_TYPE_IDS_AUDIOSUITE 'IEA1', 'IEA2'
#define AAX_PLUG_MFR_STR "Acme"
#define AAX_PLUG_NAME_STR "RackBridge\nIPEF"
#define AAX_PLUG_CATEGORY_STR "Effect"
#define AAX_DOES_AUDIOSUITE 1

#define VST3_SUBCATEGORY "Instrument|Tools"

#define APP_NUM_CHANNELS 2
#define APP_N_VECTOR_WAIT 0
#define APP_MULT 1
#define APP_COPY_AUV3 0
#define APP_SIGNAL_VECTOR_SIZE 64

#define ROBOTO_FN "Roboto-Regular.ttf"
