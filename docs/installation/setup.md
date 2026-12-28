<h1><img src="../mango-logo.png" alt="logo" width="80"/> MANGO Installation Guide</h1>

<p align="center">
  <img src="../installation-confused.png" alt="Hold on — the manual is upside down until you pick the right preset" width="360"/>
</p>

<p align="center"><em>Lots of knobs, but you only need the ones you turn on.</em></p>

## Choose your platform

Pick one guide — package lists differ, but configure/build flow is the same everywhere.

| | |
|---|---|
| <img src="logo-linux.png" alt="" width="44"/> **[Linux](setup-linux.md)** | **Debian, Ubuntu, Mint, Arch, etc.** |
| <img src="logo-apple.png" alt="" width="44"/> **[macOS](setup-macos.md)** | `brew` dependencies and build. |
| <img src="logo-windows.png" alt="" width="44"/> **[Windows](setup-windows.md)** | vcpkg classic vs manifest, CMake presets, WSL notes. |
| <img src="logo-emscripten.png" alt="" width="44"/> **[Emscripten](setup-emscripten.md)** | EMSDK-only or EMSDK + vcpkg for wasm deps. |

Quick path (any OS with deps installed):

```bash
git clone https://github.com/t0rakka/mango.git
cd mango
cmake --preset default
cmake --build build
```

`ninja install` / `cmake --install build` also installs the CLI tools `mango-compress`, `mango-decompress`, and `mango-image-encoder` into the prefix `bin` directory when `MANGO_BUILD_TOOLS` and `MANGO_INSTALL` are on (the top-level default).

Presets are described on [setup-windows.md](setup-windows.md#building) and [setup-emscripten.md](setup-emscripten.md); Linux and macOS usually start with `default`.

---

## Using mango from another CMake project

Add mango with `add_subdirectory(mango)` (or FetchContent) and link `mango-core`, `mango-image` or another library target. When mango is not the top-level project, `MANGO_BUILD_WINDOW`, `MANGO_BUILD_OPENGL`, `MANGO_BUILD_VULKAN`, `MANGO_BUILD_IMPORT3D`, `MANGO_BUILD_AUDIO`, `MANGO_BUILD_EXAMPLES`, `MANGO_BUILD_TOOLS`, `MANGO_BUILD_TESTS` and `MANGO_INSTALL` default to OFF; set the ones you need before `add_subdirectory`. At top level they default to ON. The old `BUILD_<name>` names still work at top level: a cached value is moved into the `MANGO_` option and a deprecation message is printed. `BUILD_SHARED_LIBS` is not set by mango when it is a subproject. If the parent already provides the `glslang::glslang` or `Vulkan::Vulkan` target, mango uses it instead of calling `find_package`. See `tests/consumer` for a complete project.

An application that loads Vulkan itself, for example with [volk](https://github.com/zeux/volk) and `VK_NO_PROTOTYPES`, links `mango-vulkan` with `MANGO_BUILD_WINDOW` OFF and sets two options together: `MANGO_VULKAN_HEADER`, the header mango-vulkan includes (`<volk.h>`; default `<vulkan/vulkan.h>`), and `MANGO_VULKAN_TARGET`, the target it takes that header's include path and link from (`volk`; default `Vulkan::Vulkan`, looked up with `find_package(Vulkan)` when the parent does not define it). Windowing needs the stock Vulkan prototypes, so a custom header requires windowing off. When either option's target is missing, configure stops with an error. A custom `MANGO_VULKAN_TARGET` is for subproject builds: configure stops with an error when it is set together with `MANGO_INSTALL` ON. mango-vulkan then calls Vulkan through that header's function pointers, and its VMA allocator loads its functions with `vkGetInstanceProcAddr` / `vkGetDeviceProcAddr`; load the instance and device functions (`volkLoadInstance`, `volkLoadDevice`) before constructing an `Allocator`. `tests/consumer` builds this way.

An application that already uses [VMA](https://github.com/GPUOpen-LibrariesAndSDKs/VulkanMemoryAllocator) passes its `VmaAllocator` to `mango::vulkan::Allocator(VmaAllocator, VkDevice)`; mango then allocates from it and does not destroy it. mango and the application must use one VMA: set `MANGO_VMA_IMPLEMENTATION` OFF (default ON), or build the application against mango's vendored VMA. With the option OFF, mango does not compile the vendored `VMA_IMPLEMENTATION`: the application compiles it and provides `vk_mem_alloc.h` through the `GPUOpen::VulkanMemoryAllocator` target (or `find_package(VulkanMemoryAllocator)`), and mango is compiled against that header. mango vendors VMA 3.5.0; the application's VMA can be any VMA 3.x with the functions mango calls. The option OFF is for static builds only: configure stops with an error when `BUILD_SHARED_LIBS` is ON. The owning `Allocator` constructor under `VK_NO_PROTOTYPES` with the application's VMA needs that VMA compiled with `VMA_DYNAMIC_VULKAN_FUNCTIONS` 1. `tests/consumer` builds this way too.

`TextureCompressor` and `TextureDecoder` submit to the queue they were given. Each submit waits on a fence of its own, never on the whole queue. When the application guards that queue with a lock, it sets `submit` in `TextureCompressorConfig` / `TextureDecoderConfig`: a function with the arguments of `vkQueueSubmit` that mango calls in place of it for every submit, so the lock is held only for the submit. The function must have called `vkQueueSubmit` with the given fence before it returns: mango waits on that fence next, and a deferred submit hangs the wait.

---

## How dependencies work

Mango no longer vendors every third-party library. At **configure** time CMake uses `find_package`, pkg-config, and similar probes. What you get falls into three buckets:

| Category | Behaviour |
|----------|-----------|
| **Required** | Must be present (e.g. zlib, fmt). Configure fails if missing. |
| **Optional** | Image codecs, GL/Vulkan helpers, etc. If not found, CMake **disables that feature** and continues — no extra `-D` needed. |
| **Examples / tools** | Extra packages only if you turn on `BUILD_EXAMPLES` / benchmarks that need them. |

You tune the **mango** side with `CMakeLists.txt` options (`BUILD_VULKAN`, `IMAGE_FORMAT_JXL`, `BUILD_MINIMAL`, `LIBRARY_DISABLE`, …). Optional libraries you do not install simply stay off.

### Turning off required libraries

zlib, zstd, libdeflate and lcms2 are required by default. Each one has an option, ON by default; set it OFF to build without that library (it is then not searched for). `LIBRARY_DISABLE` does not change these four.

| Option | Library | With the option OFF |
|--------|---------|---------------------|
| `LIBRARY_ZLIB` | zlib | `zlib::` uses the `deflate_zlib::` code (libdeflate, or inflatelib when `LIBRARY_DEFLATE` is OFF too). Progressive PNG decode (decode with a callback) requires zlib. Without it PNG decodes the whole image at once. Parallel PNG encode runs only for 32/64 bit RGBA. `zlib::decompress` then rejects corrupt or truncated streams (bad adler32, missing end) that it accepts with zlib. |
| `LIBRARY_ZSTD` | zstd | The `zstd` compressor is not listed (`getCompressor` throws), `zstd::` calls return an error, the ZPNG codec is not built, KTX2 zstd supercompression and zstd entries in zip/7z/HBS fail with an error. |
| `LIBRARY_DEFLATE` | libdeflate | Deflate, zlib-format and Deflate64 data decode with the bundled inflatelib, which is slower than libdeflate. `deflate_zlib::compress` uses zlib when `LIBRARY_ZLIB` is ON; raw Deflate and gzip compression and gzip decode report an error. PNG encode of luminance and indexed images needs zlib or libdeflate. |
| `LIBRARY_LCMS2` | lcms2 | No ICC color management: `ColorManager` profiles are null and `transform()` leaves pixels unchanged; CMYK JPEG/TIFF use the plain CMYK conversion. |

**Building a dependency yourself** is fine: install to `/usr/local`, a custom prefix, or point CMake at it with `CMAKE_PREFIX_PATH` (and ensure pkg-config can see it if the dependency provides `.pc` files). Re-run configure; if mango’s probe succeeds, the feature turns on.

If you are unsure what was detected, read the configure summary printed to the console (library names and disabled formats).

---

## Manual builds & awkward packages

Most optional codecs are available from distro packages or vcpkg. A few are **missing or too old** in common repos — mango still supports them if **you** supply a new enough build.

### JPEG XL (libjxl)

Mango needs **libjxl ≥ 0.9**. Some distros ship older headers (notably **Ubuntu 24.04 (noble)** `libjxl-dev`). Options:

- Install a newer libjxl (PPA, rolling distro, or [build from source](https://github.com/libjxl/libjxl)).
- Or disable at configure time: `-DIMAGE_FORMAT_JXL=OFF`.

This is the usual pattern: the format is optional; the fix is upgrade the library or turn the format off.

### JPEG XR (libjxr)

`.jxr` / HD Photo support is enabled when **libjxr** is found. Many systems have no package (Homebrew dropped it; Debian often lacks it). Arch includes `jxrlib` in the [Linux pacman line](setup-linux.md#arch-pacman); Windows can use vcpkg `jxrlib`.

**Build libjxr from source** (any platform where CMake should pick it up after install):

```bash
git clone https://github.com/cgohlke/jxrlib.git
cmake -S jxrlib -B jxrlib-build -DCMAKE_BUILD_TYPE=Release
cmake --build jxrlib-build
sudo cmake --install jxrlib-build
```

Re-configure mango; pkg-config (`libjxr`) or installed headers/libs are detected automatically.

---

## Background

A long time ago MANGO was a self-contained tree with every dependency in-tree. That shifted to package managers and optional features so maintenance stays sane. The platform pages above are starting points, not the only way to install dependencies — as long as CMake can find a library, mango can use it.
