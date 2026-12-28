#define PLUG_NAME "KernAmp"
#define PLUG_MFR "KernAmp"
#define PLUG_VERSION_HEX 0x00000200
#define PLUG_VERSION_STR "0.2.0"
// New IDs for KernAmp (2026-12-07): the fork must not share the VST3 class ID ('Zmpr' 'Zmp0') with upstream Zamphenom,
// so both can be installed side by side. Projects saved with a Zamphenom instance do not open it as KernAmp.
#define PLUG_UNIQUE_ID 'KAmp'
#define PLUG_MFR_ID 'Kern'
#define PLUG_URL_STR "https://github.com/HYP0x08/KernAmp"
#define PLUG_EMAIL_STR ""
#define PLUG_COPYRIGHT_STR "Copyright 2026 Andre Zaiats, KernAmp contributors"
#define PLUG_CLASS_NAME KernAmp

#define BUNDLE_NAME "KernAmp"
#define BUNDLE_MFR "KernAmp"
#define BUNDLE_DOMAIN "com"

#define SHARED_RESOURCES_SUBPATH "KernAmp"

// Mono OR stereo in -> stereo out (main out = DSP TX slot2 / slot3; in PROFILER mode right in = Return, right out = Send).
#define PLUG_CHANNEL_IO "1-2 2-2"

#define PLUG_LATENCY 0
#define PLUG_TYPE 0
// MIDI in since 2026-11-19: Program Change selects a rig (panel/MidiAssign.h). In VST3 this adds an event
// input bus; the audio buses are unchanged.
#define PLUG_DOES_MIDI_IN 1
#define PLUG_DOES_MIDI_OUT 0
#define PLUG_DOES_MPE 0
// v0: no params/state to serialize -- declaring empty chunks is a known host-incompat source.
#define PLUG_DOES_STATE_CHUNKS 0
#define PLUG_HAS_UI 1
#define PLUG_WIDTH 1400
#if defined(__linux__)
// Linux (vst/KernAmp/linux): made for a phone held sideways (20:9), with its own layout (panel/TouchPanel.h)
#define PLUG_HEIGHT 630
#else
#define PLUG_HEIGHT 440
#endif
#define PLUG_FPS 60
#define PLUG_SHARED_RESOURCES 0
// Host resizing on (2026-11-19): with it off, a VST3 host that resizes the view after the plug-in asked for it
// (the Size menu: IGraphics::Resize -> plugFrame->resizeView -> view->onSize) got kResultFalse from iPlug2's
// onSize and put the window back -- the Size menu worked in the app only. KernAmp turns any host size into a
// scale of the fixed 1400 x 440 layout (OnParentWindowResize) and keeps the aspect (ConstrainEditorResize).
#define PLUG_HOST_RESIZE 1
#define PLUG_MIN_WIDTH (PLUG_WIDTH * 2 / 5)
#define PLUG_MIN_HEIGHT (PLUG_HEIGHT * 2 / 5)
#define PLUG_MAX_WIDTH (PLUG_WIDTH * 2)
#define PLUG_MAX_HEIGHT (PLUG_HEIGHT * 2)

#define AUV2_ENTRY KernAmp_Entry
#define AUV2_ENTRY_STR "KernAmp_Entry"
#define AUV2_FACTORY KernAmp_Factory
#define AUV2_VIEW_CLASS KernAmp_View
#define AUV2_VIEW_CLASS_STR "KernAmp_View"

#define AAX_TYPE_IDS 'KAP1', 'KAP2'
#define AAX_TYPE_IDS_AUDIOSUITE 'KAA1', 'KAA2'
#define AAX_PLUG_MFR_STR "KernAmp"
#define AAX_PLUG_NAME_STR "KernAmp\nKAMP"
#define AAX_PLUG_CATEGORY_STR "Effect"
#define AAX_DOES_AUDIOSUITE 1

#define VST3_SUBCATEGORY "Fx|Distortion"

#define CLAP_MANUAL_URL "https://github.com/HYP0x08/KernAmp"
#define CLAP_SUPPORT_URL "https://github.com/HYP0x08/KernAmp"
#define CLAP_DESCRIPTION "Kemper Profiler DSP amp emulator (prototype)"
#define CLAP_FEATURES "audio-effect", "distortion"

#define APP_NUM_CHANNELS 2
#define APP_N_VECTOR_WAIT 0
#define APP_MULT 1
#define APP_COPY_AUV3 0
#define APP_SIGNAL_VECTOR_SIZE 64

#define ROBOTO_FN "Roboto-Regular.ttf"
