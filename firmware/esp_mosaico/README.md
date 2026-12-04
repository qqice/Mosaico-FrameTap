# Mosaico-FrameTap firmware

Native firmware for the ESP-IDF `release/v6.2` `esp32s31` target.
See the [project README](../../README.md), [build guide](../../docs/build.md)
and [validation notes](../../docs/development.md) for current functionality.

The project includes normal-mode Pocket 3 control, relative yaw/pitch head tracking,
physical shutter, radial settings menus and experimental low-frame-rate H.264 preview.
The preview is software decoded, not a hardware H.264 path.

Initialize the pinned OpenH264 submodule and activate the matching SDK and Python
environment. From the repository root, run `./scripts/mosaico.sh configure` then
`./scripts/mosaico.sh build` on macOS; use `./scripts/mosaico.ps1` on Windows.
Do not substitute esp32s3 or patch SDK sources. Builds use at most two jobs
and check the resolved Kconfig and factory app offset.
The flash helper writes only the application at 0x20000 and assumes a separately
verified compatible factory partition layout. See the build guide before flashing.
