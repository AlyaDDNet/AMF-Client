# AMF Client Nova Linux portable requirements

This portable archive targets x86_64 Linux and is built on Ubuntu 22.04. The build baseline currently requires glibc 2.34 or newer; the final CI report records the highest GLIBC, GLIBCXX, and CXXABI versions required by every ELF shipped in the archive. Do not infer broader compatibility from the build alone.

The release packaging step copies the linked FFmpeg runtime closure and its license notices. It also bundles any dynamically linked VAAPI and VDPAU dispatcher libraries (`libva*` and `libvdpau`) with `$ORIGIN` RUNPATH. It does not bundle glibc, Mesa/OpenGL/Vulkan implementations, GPU kernel drivers, or hardware-specific VAAPI/VDPAU drivers. Hardware acceleration therefore depends on a driver supported by the host distribution; the client must still launch if no hardware video driver is available.

The host must provide the runtime libraries reported as external in `linux-elf-audit.txt`, especially SDL2, OpenGL/EGL and Vulkan loaders, X11 or Wayland client libraries, ALSA/PulseAudio-compatible libraries, libcurl, D-Bus, and DRM/GBM dispatch. D-Bus and audio services are optional at runtime: unavailable services disable their integrations and must not prevent the client from starting. No FFmpeg development package or FFmpeg 58 runtime is required because the FFmpeg closure is shipped in the archive.

The beta workflow validates the exact extracted archive in clean Arch Linux, Ubuntu 24.04, Debian stable, and Fedora current containers. `LINUX-DISTRO-RUNTIME/` in the full beta bundle records each image's actual OS release, glibc version, installed runtime package set, full ELF dependency/RUNPATH report, and client/server smoke results. These container checks use Xvfb/software rendering; they do not validate a particular physical GPU, audio device, or host-installed hardware video driver.

The Linux updater operates on a user-writable portable directory and does not require root. Keep the whole extracted directory together so the updater, bundled libraries, resources, and `$ORIGIN` RUNPATH remain valid.
