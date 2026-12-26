[← Installation guide](setup.md)

# Linux

Debian-family and Arch-family distros share the same configure/build steps below; only the package manager lines differ.

<h2><img src="logo-linux.png" alt="" width="80"/> Debian, Ubuntu, Mint (apt)</h2>

Raspberry Pi OS and other apt-based distros use the same packages.

### Dependencies

    sudo apt-get install cmake ninja-build pkg-config g++ libfmt-dev zlib1g-dev libdeflate-dev libzstd-dev liblcms2-dev libjxl-dev libopenjp2-7-dev libwebp-dev libavif-dev libheif-dev libraw-dev liblz4-dev libbz2-dev mesa-common-dev libgl1-mesa-dev libegl-dev glslang-dev libfreetype-dev libharfbuzz-dev libjpeg-dev libpng-dev libx11-dev libxext-dev libxrandr-dev libx11-xcb-dev libxcb1-dev libxcb-xkb-dev libxcb-keysyms1-dev libxcb-icccm4-dev libxcb-randr0-dev libxcb-sync-dev libxcb-glx0-dev libxkbcommon-dev libxkbcommon-x11-dev libwayland-dev libwayland-bin wayland-protocols libdecor-0-dev libvulkan-dev

Use those package names as written. apt installs the current distro version. Debian puts the shared-library ABI in some names (`zlib1g-dev`, `libopenjp2-7-dev`, `libdecor-0-dev`); those numbers have stayed the same on recent Debian, Ubuntu 22.04–26.04, and matching Mint. The JPEG 2000 development package is `libopenjp2-7-dev`.

**Ubuntu 24.04 (noble):** distro `libjxl-dev` may be too old — see [JPEG XL on the hub page](setup.md#jpeg-xl-libjxl).

glTF parsing does not use distro simdjson. fastgltf 1.0 needs simdjson 5.0 or newer (Ubuntu 24.04 ships 3.6.4, and 26.04 is still short of the file-mapping API). simdjson 5.3.0, simdutf 9.3.3, and fastgltf 1.0.2 are vendored. The reason is next to the `mango-import3d` target in `cmake/mango_libraries.cmake`.

<h2 id="arch-pacman"><img src="logo-archlinux.png" alt="" width="80"/> Arch (pacman)</h2>

Manjaro, EndeavourOS, and other pacman-based distros use the same packages.

### Dependencies

    sudo pacman -S cmake ninja pkgconf gcc fmt zlib libdeflate zstd lcms2 libjxl openjpeg2 libwebp libavif libheif libraw lz4 bzip2 jxrlib mesa glu glslang freetype2 harfbuzz libjpeg-turbo libpng vulkan-headers vulkan-icd-loader libx11 libxext libxrandr libxcb xcb-util-keysyms xcb-util-wm libxkbcommon libxkbcommon-x11 wayland wayland-protocols libdecor

## Building

    cmake -S . -B build -G "Ninja"
    cd build
    ninja
    sudo ninja install

Installs the libraries, headers, and the CLI tools `mango-compress`, `mango-decompress`, and `mango-image-encoder`.

Or use the repo preset: `cmake --preset default` then `cmake --build build`.

Omit `-G "Ninja"` if you prefer Make. Tune mango with CMake options in `CMakeLists.txt` before building.

### Wayland & window backends

The apt/pacman lines include Xlib, Xcb, and Wayland. Backends that are found are compiled in; the active one is chosen at runtime. Wayland is increasingly the default session (e.g. Linux Mint / Cinnamon), so Wayland packages are recommended: `libwayland-dev` + `libwayland-bin` + `wayland-protocols` (+ `libdecor-0-dev`) on apt, or `wayland` + `wayland-protocols` (+ `libdecor`) on pacman. Without them, CMake disables `ENABLE_WAYLAND` and builds X11/Xcb only.

`libdecor-0-dev` / `libdecor` is optional at configure time but needed for window chrome on GNOME Wayland (title bar, move, resize). Hyprland and KWin draw decorations themselves. A successful Wayland+libdecor configure prints `Wayland (libdecor)` under `[WindowSystem]`; `Wayland` alone means libdecor was not found. `libwayland-bin` provides `wayland-scanner`, which the Wayland backend needs at build time.
