# AM9 native video-processing module (experimental ABI 1)

The separate shared object is built and installed with the experimental Kodi
branch. It can also be rebuilt independently with the CoreELEC target
toolchain: build the CMake target `video-processing-am9-zip` and use the ZIP
matching the device's architecture.

The prototype does not yet register a new Kodi add-on manager instance type.
For replacement testing, extract the ZIP on the AM9 into
`/storage/.kodi/addons/` so that
`/storage/.kodi/addons/video.processing.am9/libvideo-processing-am9.so`
exists, then restart Kodi. Only use trusted binaries. Removing that directory
and restarting falls back to the tested image's system module. Existing
2D/3D quality and cadence settings still control activation; both off uses
standard playback. Missing/incompatible modules do not select the MEMC codec.

The ZIP does not contain model weights or proprietary ADLA runtime libraries.
It relies on the same GE2D capture kernel driver, VPU and ADLA runtime/models
as the original AM9 integration. Do not redistribute proprietary runtime
libraries without authorization.
