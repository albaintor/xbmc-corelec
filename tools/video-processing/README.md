# Video processing module prototype (CoreELEC AM9)

This is the experimental ABI and AM9 reference implementation, intended for
performance comparison with `am9-memc-clean-review`, not an upstream-ready
Kodi add-on manager API yet.

## Data path

1. The existing AM9 VPU/GE2D capture adapter and MVC decoder provide decoded
   pictures. MVC/frame-packed input must give **two distinct views**; the
   adapter packs both horizontally into a single I420 buffer. Top/bottom
   input is normalized to this same horizontal layout. The existing decoder
   records duplicate-view fallback explicitly if a dependent view is missing.
2. Kodi retains both source-frame references and schedules source pairs using
   the existing presentation clock. The prepare hook borrows their mapped
   planes during the call, runs the same CPU preparation as before and queues
   input for the module's asynchronous NPU worker. The worker does not retain
   a Kodi frame; opaque prepared results can outlive the decoder.
3. On the existing GLES thread, the render hook receives descriptors and
   the prepared-result handle. It can import borrowed DMA-BUF descriptors
   with its own fence/FD lifetime, or use the existing fallback upload.
   It returns three GLES texture names; Kodi samples them directly. No
   image data is marshalled or copied **at the module boundary**.
4. Kodi still chooses timing, synchronizes audio, renders the GUI/subtitles,
   and selects left/right viewports, SBS or TAB composition and HDMI 3D
   signalling. Both eye passes reuse the same packed result and phase.

The ABI describes working and presentation layout separately. The AM9
module accepts mono and normalized SBS; directly importing frame-packed or
separate-eye buffers would require additional negotiated formats.

Only the clock/capture adapter, frame metadata and UI/HDMI integration stay
in Kodi for this first A/B prototype. The GPU shaders, RIFE, inference
worker, alignment and NPU discovery are in the replaceable shared module.
A subsequent upstream proposal should generalize the remaining
platform-specific scheduling/capture hooks and add a real add-on instance
type/manager registration.

## Build and test

The CoreELEC Amlogic Kodi CMake build installs the module separately in
`/usr/lib/kodi/video-processing/`. A replacement ZIP can be generated with
`video-processing-am9-zip` (see [INSTALL](am9/INSTALL.md)). Native desktop
tests require a C++17 compiler, fmt headers and GLES/EGL. Run:

```sh
tools/video-processing/tests/run.sh
```

The test loads the module through the ABI using dlopen, exercises incorrect
versions and absent libraries, checks actual GLES 2D and distinct-eye stereo
output, repeated eye reuse, stream change, invalid input, and field lifetime
after decoder shutdown. The test-only fake SDK exercises NPU routing,
asynchronous preparation and field consumption. It cannot certify physical
NPU throughput, DMA-BUF driver import or HDMI presentation timing.

On the AM9 use the same video, same quality/cadence settings, same display
mode and same runtime/model version for the direct and modular builds.
Compare 2D 1080p SDR, packed SBS/TAB, and an MVC clip; check the 3D Kodi GUI
and subtitles, stereo eye order, seeks, pause/resume, and output mode.

The modular build should log `Video processing: loaded AM9 MEMC ABI 1`.
Compare `AM9 VPU cadence`, `AM9 RIFE ADLA completed`,
`AM9 GLES DMA-BUF imported`, `AM9 GLES level ... submitted/s`,
`AM9 MEMC MVC clock` and `AM9 GLES MVC display-clock`. Count genuine
displayed frames separately from software submissions. Test a fallback with
both settings Off and a missing/incompatible module. None of the simulated
tests prove real-time 60 Hz output on the AM9.
