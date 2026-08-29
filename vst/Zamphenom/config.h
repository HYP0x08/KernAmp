#define PLUG_NAME "Zamphenom"
#define PLUG_MFR "Zamphenom"
#define PLUG_VERSION_HEX 0x00000100
#define PLUG_VERSION_STR "0.1.0"
#define PLUG_UNIQUE_ID 'Zmp0'
#define PLUG_MFR_ID 'Zmpr'
#define PLUG_URL_STR "https://github.com/andrezaiats/zamphenom"
#define PLUG_EMAIL_STR ""
#define PLUG_COPYRIGHT_STR "Copyright 2026 Andre Zaiats"
#define PLUG_CLASS_NAME Zamphenom

#define BUNDLE_NAME "Zamphenom"
#define BUNDLE_MFR "Zamphenom"
#define BUNDLE_DOMAIN "com"

#define SHARED_RESOURCES_SUBPATH "Zamphenom"

// Mono OR stereo in -> stereo out. slot0=L, slot1=R from the DSP tap.
#define PLUG_CHANNEL_IO "1-2 2-2"

#define PLUG_LATENCY 0
#define PLUG_TYPE 0
#define PLUG_DOES_MIDI_IN 0
#define PLUG_DOES_MIDI_OUT 0
#define PLUG_DOES_MPE 0
// v0: no params/state to serialize -- declaring empty chunks is a known host-incompat source.
#define PLUG_DOES_STATE_CHUNKS 0
#define PLUG_HAS_UI 1
#define PLUG_WIDTH 640
#define PLUG_HEIGHT 560
#define PLUG_FPS 60
#define PLUG_SHARED_RESOURCES 0
#define PLUG_HOST_RESIZE 0

#define AUV2_ENTRY Zamphenom_Entry
#define AUV2_ENTRY_STR "Zamphenom_Entry"
#define AUV2_FACTORY Zamphenom_Factory
#define AUV2_VIEW_CLASS Zamphenom_View
#define AUV2_VIEW_CLASS_STR "Zamphenom_View"

#define AAX_TYPE_IDS 'ZAP1', 'ZAP2'
#define AAX_TYPE_IDS_AUDIOSUITE 'ZAA1', 'ZAA2'
#define AAX_PLUG_MFR_STR "Zamphenom"
#define AAX_PLUG_NAME_STR "Zamphenom\nZAMP"
#define AAX_PLUG_CATEGORY_STR "Effect"
#define AAX_DOES_AUDIOSUITE 1

#define VST3_SUBCATEGORY "Fx|Distortion"

#define CLAP_MANUAL_URL "https://github.com/andrezaiats/zamphenom"
#define CLAP_SUPPORT_URL "https://github.com/andrezaiats/zamphenom"
#define CLAP_DESCRIPTION "Kemper Profiler DSP amp emulator (prototype)"
#define CLAP_FEATURES "audio-effect", "distortion"

#define APP_NUM_CHANNELS 2
#define APP_N_VECTOR_WAIT 0
#define APP_MULT 1
#define APP_COPY_AUV3 0
#define APP_SIGNAL_VECTOR_SIZE 64

#define ROBOTO_FN "Roboto-Regular.ttf"
