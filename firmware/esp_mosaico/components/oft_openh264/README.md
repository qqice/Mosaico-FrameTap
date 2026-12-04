# Decoder dependency

Unmodified Cisco OpenH264 v2.6.0 submodule, commit
`652bdb7719f30b52b08e506645a7322ff1b2cc6f`. Run `git submodule update --init`
after cloning. Preserve vendor/LICENSE when distributing source/binaries.
Only common and decoder C++ sources are linked, no encoder or architecture assembly.
The local sysctl compatibility header answers CPU-count queries only. Missing
pthread scope/scheduling attribute functions reject use with ENOTSUP; decoder
threads are disabled. The firmware owns its low-priority single decoder task.
Two length-overload bridges cover upstream's int32_t declarations versus int
definitions on the S31 newlib ABI (both32-bit, distinct C++ types). No upstream
source or SDK file is patched. Upstream-only compilation uses C++11 and permits
its warnings; the application keeps normal strict warnings.
The default build uses the pinned decoder without phase-timing hooks or picture
pool logging. It retains upstream's picture reserve and the local PSRAM allocator.
For bench builds only, export `OFT_H264_BENCH=1` before configuring and keep the
same environment for the build. This enables signature-checked copies of selected
decoder sources for phase timing and picture-pool diagnostics. Optional variants
are `OFT_CABAC32=1` or `compact`, `OFT_CABAC_IRAM=1` (not with CABAC32), and
`OFT_RESIDUAL_IRAM=1`. Unset these variables and reconfigure to return to default.
The explicit on-board replay uses an immutable compressed sample and hashes RGB
output without presenting replayed frames as live video. Per-phase replay
counters require a bench build.
The captured Pocket3 High-profile IDR and following P pictures decode on-board;
this is not blanket compatibility with every High-profile stream. Compilation
uses O3 plus upstream's no-strict-aliasing requirement. Sustained input-rate
decoding remains unachieved. No SDK/camera-firmware change.
