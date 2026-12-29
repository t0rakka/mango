[← Installation guide](setup.md)

<h1><img src="logo-emscripten.png" alt="logo" width="80"/> Emscripten (wasm)</h1>

Work in progress, but partially working. Activate the [Emscripten SDK](https://emscripten.org/docs/getting_started/downloads.html) so `EMSDK` is set.

## EMSDK only

    cmake --preset emscripten
    cmake --build --preset emscripten

No vcpkg. Optional codecs that are not available for wasm stay disabled via `find_package`. Fine on Linux/macOS when you only need a core wasm build.

## EMSDK + vcpkg (recommended on Windows)

Needs `EMSDK` and `VCPKG_ROOT`. Manifest mode installs wasm deps (`wasm32-emscripten`):

    cmake --preset emscripten-vcpkg
    cmake --build --preset emscripten-vcpkg

The target is currently node; the cmake configuration enables native filesystem access for testing.

Preset overview also appears on [setup-windows.md](setup-windows.md#building).

## WebGPU browser examples

The experimental `webgpu` preset builds two C++20 examples with
[Emdawnwebgpu](https://dawn.googlesource.com/dawn/+/refs/heads/main/src/emdawnwebgpu/README.md).
It uses WebAssembly SIMD and the browser animation loop. The Node filesystem,
pthread pool, native windows, OpenGL and Vulkan are disabled. The two
`emscripten` presets above still target Node.

### First build

Activate the SDK in your shell and run the commands below from the Mango root.
Tested with Emscripten 7.0.5, Ninja and fmt 12.1.0. The SDK fetches its own
Emdawnwebgpu port on first use. Mango Core also needs fmt built for wasm.
If you have it already, pass `-Dfmt_DIR=/path/to/wasm/lib/cmake/fmt` when
configuring Mango and skip the following dependency build.

```sh
git clone --branch 12.1.0 --depth 1 https://github.com/fmtlib/fmt.git build-emscripten/fmt-src
emcmake cmake -G Ninja -S build-emscripten/fmt-src -B build-emscripten/fmt-build \
    -DCMAKE_BUILD_TYPE=Release -DCMAKE_CXX_STANDARD=20 -DFMT_TEST=OFF -DFMT_DOC=OFF \
    -DCMAKE_INSTALL_PREFIX="$PWD/build-emscripten/deps"
cmake --build build-emscripten/fmt-build --target install
```

### Build and serve

```sh
cmake --preset webgpu
cmake --build --preset webgpu
python3 -m http.server 8000 --bind 127.0.0.1 --directory build-emscripten/webgpu/site
```

* [wgpubasic](http://127.0.0.1:8000/wgpubasic/) draws the indexed cube from
  `vkbasic` using the same vertex colors, winding and Mango transforms.
  Resize the browser to exercise surface and depth attachment recreation.
* [wgpuwobble](http://127.0.0.1:8000/wgpuwobble/) runs the 360 × 200
  oscilloscope effect from `wobble` on the GPU. A compute pass updates the
  phosphor history in a storage buffer. A render pass draws the trace and grid.

Each example directory is self-contained. Serve its HTML, JS and wasm files
together over localhost or HTTPS with the wasm MIME type `application/wasm`.
The browser needs a working WebGPU adapter. No cross-origin isolation headers
are needed for these single-threaded builds.

### Linux Chromium reports no adapter

If the page loads but `requestAdapter` returns null, check `chrome://gpu`
for the active WebGPU adapter. On Linux Mint with NVIDIA we verified these
launch options in Chromium and Flatpak Chrome 159. They select Vulkan for
the browser and ANGLE. Use a separate profile so a running browser cannot
silently reuse its existing process and ignore the options.

With the server running, choose one of the following in a second terminal.
The Mint Chromium launcher provides `--temp-profile`.

```sh
chromium --temp-profile --enable-features=Vulkan --use-angle=vulkan \
    http://127.0.0.1:8000/wgpubasic/ http://127.0.0.1:8000/wgpuwobble/

flatpak run com.google.Chrome --user-data-dir=/tmp/mango-webgpu \
    --enable-features=Vulkan --use-angle=vulkan \
    http://127.0.0.1:8000/wgpubasic/ http://127.0.0.1:8000/wgpuwobble/
```

These settings apply to that browser process only. See the
[Chrome WebGPU troubleshooting guide](https://developer.chrome.com/docs/web-platform/webgpu/troubleshooting-tips)
for other platforms and diagnostics.

### C++ integration

With the Emscripten toolchain, enable `MANGO_BUILD_WEBGPU`, include
`<mango/webgpu/webgpu.hpp>` and link `mango::webgpu`. Derive from
`mango::webgpu::WebGPUWindow` and pass a shared instance to
`WebGPUWindow::run`. It requests an adapter and device asynchronously.
The page supplies a CSS-sized canvas with id `canvas` by default.

Create pipelines in `onDeviceReady`, size-dependent attachments in
`onResize`, and submit commands in `onDraw`. The draw callback receives
the current texture view and elapsed seconds. The browser presents the
frame on return. Device loss stops the loop and calls `onError`.
