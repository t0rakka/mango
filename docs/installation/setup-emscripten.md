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

The experimental `webgpu` preset builds three C++20 graphics examples with
[Emdawnwebgpu](https://dawn.googlesource.com/dawn/+/refs/heads/main/src/emdawnwebgpu/README.md).
The preset also builds CPU benchmarks and filesystem tests. It uses
WebAssembly SIMD and the browser animation loop. The default browser build
disables pthreads, native windows, OpenGL and Vulkan. The two
`emscripten` presets above still target Node.

### Build and serve

From the Mango root, activate the SDK in your shell (adjust the path if
needed). The first build needs internet access. CMake builds fmt 12.1.0 and Zstd 1.5.7
for WebAssembly. Emscripten downloads Emdawnwebgpu and libjpeg.
To reuse an existing wasm build of fmt, add
`-Dfmt_DIR=/path/to/wasm/lib/cmake/fmt` to the configure command.

Tested with Emscripten 7.0.5 and Ninja.

```sh
source ../emsdk/emsdk_env.sh
cmake --preset webgpu
ninja -C build-webgpu server
```

From inside `build-webgpu`, run `ninja server`. The target builds
the examples and tests and starts a local Python 3 HTTP server. Leave it running while
using the examples and press Ctrl+C to stop it. To build without serving,
run `cmake --build --preset webgpu` from the Mango root.

On Arch Linux, start Chromium from a second terminal with the server running.
Close existing Chromium windows first so the new process picks up the flag.

```sh
chromium --enable-features=Vulkan http://127.0.0.1:8000/
```

* [wgpubasic](http://127.0.0.1:8000/wgpubasic/) draws the indexed cube from
  `vkbasic` using the same vertex colors, winding and Mango transforms.
  Press Space to pause or resume and drag with the left mouse button to rotate.
  Resize the browser to exercise surface and depth attachment recreation.
* [wgpuwobble](http://127.0.0.1:8000/wgpuwobble/) runs the 360 × 200
  oscilloscope effect from `wobble` on the GPU. A compute pass updates the
  phosphor history in a storage buffer. A render pass draws the trace and grid.
* [wgpuimage](http://127.0.0.1:8000/wgpuimage/) displays a sampled WebGPU texture.
  Press **1** for CPU JPEG decoding, **2** for WebGPU JPEG decoding and **3**
  for the transparent PNG. Press **4** to check upload layout. The five columns
  should be white, red, green, blue, white above white, cyan, magenta, yellow,
  white. This exercises padded rows, a flipped BGR patch and a destination
  offset. Rapidly switching images cancels the previous request.
  Press **5** for JPEG checks. Look for `JPEG checks: 0 failed` on screen
  and individual results in the browser console.
* [jpeg_benchmark](http://127.0.0.1:8000/jpeg_benchmark/) runs the CPU codecs
  in a Web Worker without requiring a GPU. It embeds `conquer.jpg` and runs
  `--nomt --count 10` by default. Mango reports ten decode and encode times, their mean
  and their minimum. Each other codec runs once with its own settings.
  Browser file I/O uses the in-memory filesystem. For a native comparison,
  run the following from the repository root with a native build configured.
  The benchmark writes its output JPEGs into the build directory.

```sh
cmake --build build --target jpeg_benchmark
(cd build && ./examples/image/jpeg_benchmark --nomt --count 10 ../examples/image/blitter/conquer.jpg)
```

Each example directory is self-contained. Serve its HTML, JS and wasm files
together over localhost or HTTPS with the wasm MIME type `application/wasm`.
Only the three graphics examples need a WebGPU adapter.

### Browser tests

Each page starts a fresh Web Worker and displays the C++ test output. The
hash and checksum tests each allocate a 256 MiB input buffer.

* [AES](http://127.0.0.1:8000/aes/) runs a known-answer test and three key sizes.
* [Hash](http://127.0.0.1:8000/hash/) checks digests and measures throughput.
* [Checksum](http://127.0.0.1:8000/checksum/) tests CRC32, CRC32C and Adler-32.
* [Compression](http://127.0.0.1:8000/core_compress/) runs selected cases from
  `core_compress`, including Zstd streaming and LZAV round trips.
* [HBS download](http://127.0.0.1:8000/hbs_fetch/) asynchronously fetches
  `test.hbs` relative to the worker, mounts the response bytes and checks the
  CRC32 of both members. Deploy the archive alongside the worker script.
  The mount borrows the response buffer and must be released before it.
* [HBS](http://127.0.0.1:8000/filesystem_hbs/) runs the Unicode round trip
  from `filesystem_hbs`. It creates an archive, mounts it from memory, checks
  member bytes, verifies the archive and compares the extracted directory.

Both browser presets support stored data, Zstd and LZAV. The built-in
inflater decodes zlib and raw DEFLATE streams. Encoding those formats requires
additional libraries. HBS uses Zstd for the index even for stored payloads.

### Browser threads

The default `webgpu` preset needs no special HTTP headers. To try four Mango
pool workers, stop the previous server and run from the repository root

```sh
cmake --preset webgpu-threads
ninja -C build-webgpu-threads server
```

Override the pool size with `-DMANGO_WEBGPU_THREADS=2` at configure time.
The tracer uses one more worker. The threaded JPEG benchmark omits `--nomt`.
The Zstd library itself uses single-threaded compression.

For shared WebAssembly memory, the threaded server sends
`Cross-Origin-Opener-Policy: same-origin` and
`Cross-Origin-Embedder-Policy: require-corp`. Set both headers on other hosts
and check that `crossOriginIsolated` is true in the browser console.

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

The canvas must be focusable for keyboard events. The example sets
`tabindex="0"` and `autofocus`. Override `onKey` to handle DOM physical key
codes and return true to suppress the default action. `onMouse` receives
backing pixel coordinates and the DOM buttons mask. Reset held state on
`onFocus(false)`.

With the Emscripten toolchain, enable `MANGO_BUILD_WEBGPU`, include
`<mango/webgpu/webgpu.hpp>` and link `mango::webgpu`. Derive from
`mango::webgpu::WebGPUWindow` and pass a shared instance to
`WebGPUWindow::run`. It requests an adapter and device asynchronously.
The page supplies a CSS-sized canvas with id `canvas` by default.

Create pipelines in `onDeviceReady`, size-dependent attachments in
`onResize`, and submit commands in `onDraw`. The draw callback receives
the current texture view and elapsed seconds. The browser presents the
frame on return. Device loss stops the loop and calls `onError`.

### Texture decoding

Include `<mango/webgpu/texture_decoder.hpp>` and link `mango::webgpu`.
Use `createTexture(device, surface)` for existing pixels. Use
`uploadTexture(queue, texture, surface, x, y)` to update a rectangle. Both
accept Mango surfaces, including cropped views and flipped rows. Uploads
target the base level of an RGBA8 UNORM or sRGB texture with CopyDst usage.

For encoded bytes, keep a `webgpu::TextureDecoder` on the device owner
thread. Pass `decode()` a memory range, filename and callback. It copies
the bytes and checks the header synchronously. A rejected request has no
handle and returns its error immediately.
Each accepted request gets a Ready, Failed or Cancelled callback. Retain the
returned WebGPU texture or a view of it for later draws. The decoder cancels
outstanding requests at destruction, so callback state must outlive it.

By default, call `process()` from `onDraw()` to control how much work runs
per frame. For an interactive viewer, use the same scheduling as `wgpuimage`.

```cpp
using mango::webgpu::TextureDecoder;
TextureDecoder decoder(device, TextureDecoder::Scheduling::Automatic);
```

Automatic scheduling posts work and callbacks to the owner event loop.
It needs no `process()` calls. On the threaded preset, it prepares compute
JPEGs up to 1 MiB on the owner thread to avoid worker handoff latency.
Larger scans and CPU fallback use the worker pool. Manual scheduling keeps
all threaded scan preparation on workers.

The default preset runs CPU work inline on the owner thread. The threaded preset
can decode independent images on pool workers. Each image uses one CPU
decoder. Uploads and callbacks stay on the owner thread. The example reports
CPU decode and texture allocation plus queue write time separately. These
exclude header parsing, queue wait and GPU execution. Ready means the image
can be sampled by later commands on the same queue.

The initial path decodes the base image to RGBA8. It selects a linear or
sRGB texture from the header and does not apply ICC transforms, generate
mipmaps or retain HDR precision.

### WebGPU JPEG decoding

CPU decoding is the default. To request compute for an encoded image, pass
the path as the fourth argument.

```cpp
auto request = decoder.decode(bytes, "scene.jpg", callback,
                              mango::webgpu::TextureDecodePath::Compute);
```

The CPU parses the header, prepares Huffman tables and removes byte stuffing.
WGSL decodes the compressed scan, reconstructs DC predictors, performs the
inverse DCT and converts the pixels to RGBA8. Coefficients stay on the GPU.
The decoder checks eight bytes of status before returning the sRGB
texture. Check `TextureResult::path` for the actual decoder and `fallback`
for the reason when a compute request runs on the CPU.

The compute path accepts single-scan, 8-bit sequential Huffman JPEGs with
grayscale or YCbCr sampling (4:4:4, 4:2:2, 4:4:0 and 4:2:0). Restart intervals
must cover whole MCU rows. Progressive images, unsupported layouts, scans
over 32 MiB, coefficient buffers over 128 MiB and unsuccessful GPU verification
fall back to CPU decoding. Device storage limits also apply.

In `wgpuimage`, compare **1** and **2** on the same JPEG. The first compute
request builds pipelines. The decoder retains its scratch buffers and one
intermediate texture for reuse. Every result owns a separate sRGB texture.

* **Decode** uses WebGPU timestamp queries (`gpu_ns`) for the compute pass,
  from Huffman decoding through pixel output. It excludes buffer clears, the
  sRGB copy and readback. Browsers may round timestamps. When queries are
  unavailable, `gpu_ns` is zero and the example omits this measurement.
* **Prepare** measures CPU scan preparation (`prepare_us`).
* **Setup to readback** (`compute_us`) includes pipeline setup, allocation,
  submission, GPU work, the copy and the wait for asynchronous status readback.
  It includes the decode interval.
* **READY** means ready to render. Both modes time the decode request through
  the result callback, when the next draw on the same queue can sample the
  texture. CPU mode reaches this point after queuing the upload. GPU mode
  waits for verification readback. READY includes the preceding stages and
  excludes file loading, drawing and presentation.

Key **5** separately reads back full textures and checks each channel against
the scalar CPU decoder with a tolerance of two levels for color rounding.
It also verifies fallback for progressive and partial-row restart images.
