# Experimental video processor ABI 3 (CoreELEC AM9 host)

The actual processor lives in the independent
[AM9 extension repository](https://github.com/albaintor/kodi-video-processing-am9).
Kodi does not compile or package the engine. A compatible native add-on
declares the `kodi.videoprocessor` extension point with a platform library
and requires `kodi.binary.instance.videoprocessor` version 3.0.0.
The versioned [public API header](../../xbmc/addons/kodi-dev-kit/include/kodi/c-api/addon-instance/video_processor.h)
is independent of Kodi internal C++ types.

Install the target platform ZIP through the Kodi add-on manager. Settings >
Player > Videos lets users select a video processor or automatically use the
only enabled installed processor. The selected add-on owns its settings. Both quality settings off mean ordinary
playback. Incompatible, missing, disabled or unsupported processors bypass
the MEMC adapter. Modules are selected at stream open and shared by the
decoder, prepared field handles and renderer. The registry prevents binary
updates or unloads while any of these references are alive.

This host prototype preserves existing AM9 VPU/GE2D capture, MVC stereo
normalization, cadence, GUI, A/V sync and HDMI signalling. MEMC settings,
scene detection, compressed-packet classification, MVC software decoding
and decoder skip policy are provided by the add-on. The renderer obtains
linear DMA-BUF planes via the existing CVideoBuffer descriptor API. ABI 3 supports
stream capability negotiation and 8-bit I420 input in mono or SBS-normalized
stereo, rendered in GLES. Third-party processors can implement the ABI
without depending on RIFE, ADLA or AM9 models. The host bridge is currently
AM9-specific; other formats, OSes and decoders would require further host work. No engine implementation or model
weights are maintained in this tree.

The module's independent native tests exercise ABI negotiation, stream
capabilities, dynamic-library lifetime, real GLES stereo rendering and the
simulated NPU path. Build and verify full Kodi and install the ZIP on AM9 to
confirm the UI integration and actual presentation cadence.
