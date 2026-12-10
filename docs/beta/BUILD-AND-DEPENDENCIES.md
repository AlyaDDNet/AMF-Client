# AMF 2.1 Nova beta: reproducible build notes

This branch is a closed-beta build target, not an official release. The CI workflow builds Windows x64 Release and Debug, Linux x86_64 Release, and Android APK from one commit. Repository submodules are checked out recursively at the gitlink revisions recorded by that commit.

## CI platforms and dependencies

- Windows: Windows Server 2022 runner, MSVC x64, Vulkan SDK 1.3.296.0, bundled DDNet libraries, CMake, and Rust stable.
- Linux: Ubuntu 22.04 runner, CMake/Ninja, SDL2/OpenGL/Vulkan, SQLite, FFmpeg, FreeType, libdbus-1, and libpulse-simple development files. Existing D-Bus MPRIS and PulseAudio-compatible visualizer sources are enabled only when their public system dependencies exist. PipeWire can be used through its PulseAudio-compatible server interface.
- Android: the checked-in DDNet Android scripts install the SDK/NDK versions expected by this source tree; the beta workflow builds supported ABIs and signs with a disposable CI test key. Package ID: `org.amfclient.nova`.

## Source archive

The source ZIP is made from a recursive checkout and includes submodule contents at their pinned gitlink revisions. It excludes Git metadata, generated build directories, local profiles, logs, and signing keys. `scripts/ci/package_source.py` performs a secret-pattern scan and archive validation.

## Platform limits

- Android has no Android MediaSession/Notification Listener bridge for controlling third-party apps. It does not request notification access or capture another app's audio. Shared Music Player code compiles, but external-app metadata, control, and visualizer behavior is not claimed as supported on Android.
- Linux MPRIS and PulseAudio capture require a user D-Bus session, a compatible MPRIS player, and a PulseAudio-compatible server. The client remains usable when these are absent; the CI runner cannot prove integration with every desktop player.
- Android is a client-only APK; DDNet-Server and the Windows updater are not shipped. Linux/Android updates are manual and do not install Windows portable packages.
- CI and emulator checks validate builds and startup only. They do not replace tests on real GPUs/audio devices, every Android device, or gameplay-level manual regression tests.

## Reproduce

Start from a clean checkout, run `git submodule update --init --recursive` to restore the exact revisions recorded in the tree, and follow the platform scripts under `scripts/android` and the CMake commands in `.github/workflows/amf-beta.yml`. That workflow is the authoritative beta build record.
