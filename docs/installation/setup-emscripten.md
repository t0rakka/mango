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

The experimental `webgpu` preset builds C++20 graphics examples with
[Emdawnwebgpu](https://dawn.googlesource.com/dawn/+/refs/heads/main/src/emdawnwebgpu/README.md).
The preset also builds CPU benchmarks and filesystem tests. It uses
WebAssembly SIMD and the browser animation loop. The default browser build
disables pthreads, native windows, OpenGL and Vulkan. The two
`emscripten` presets above still target Node.

### Build and serve

From the Mango root, activate the SDK in your shell (adjust the path if
needed). The first build needs internet access. CMake builds fmt 12.1.0, Zstd 1.5.7 and Little CMS 2.17
for WebAssembly. Emscripten downloads Emdawnwebgpu, libjpeg, FreeType and HarfBuzz.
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

The [launcher](http://127.0.0.1:8000/) groups WebGPU demos and tests,
WebAssembly benchmarks, audio, compression and archive tests.

* [Compute JPEG](http://127.0.0.1:8000/compute_jpeg/) compares Mango GPU,
  Mango CPU, `createImageBitmap()` and `Image.decode()` on one WebGPU device.
  Select a result to inspect the texture. Drop a local JPEG to change the input.
* [wgpubasic](http://127.0.0.1:8000/wgpubasic/) draws the indexed cube from
  `vkbasic` using the same vertex colors, winding and Mango transforms.
  Press Space to pause or resume and drag with the left mouse button to rotate.
  Resize the browser to exercise surface and depth attachment recreation.
* [wgpuwobble](http://127.0.0.1:8000/wgpuwobble/) shares its 512 × 288
  floating-point renderer with Vulkan Wobble. Select Trade Winds, Quicksilver
  or Slipstream with **1–3** or the arrow keys. Press **A** to toggle cycling,
  **Space** to pause or **F** for fullscreen.
* [Palette cycling](http://127.0.0.1:8000/wgpuframebuffer/) animates a
  256-sector wheel and a row of 256 matching color boxes. Follow the white
  slot clockwise and left to right across the [indexed framebuffer](#framebuffer).
  Press **B** to switch between nearest and bilinear filtering, **Space**
  to pause or **F** for fullscreen.
* [Sky Harbor](http://127.0.0.1:8000/wgpuquads/) renders instanced sprites
  to a 640 × 384 target. Move with the arrow keys or drag. Space pauses the scene.
  The startup check reads back a test pattern before displaying the scene.
* [Vector fonts](http://127.0.0.1:8000/wgpufont/) runs the desktop font
  sample with fractional zoom, four hinting modes and OpenType ligatures.
  Press **S** to cycle preview scale and **F** to toggle fullscreen.
* [Mipmap filtering](http://127.0.0.1:8000/wgpumipmap/) uses the same keys
  as the Vulkan mipmap demo. Press **1** for rotating cubes at three distances,
  **2** for a 6× nearest-neighbor enlargement of the rendered far row, or **3**
  for a scrolling ground plane split into unfiltered, trilinear and 16×
  anisotropic thirds. Hold **Space** to slow down and release it to resume
  normal speed. **F** toggles fullscreen.
* [JPEG texture](http://127.0.0.1:8000/wgpuimage/) compares CPU (**1**)
  and GPU (**2**) decoding. Both run automatically. Press either key or
  button to repeat that path and cancel any active measurement.
* [PNG transparency](http://127.0.0.1:8000/wgpupng/) composites a transparent
  texture over a checkerboard in linear color.
* [Upload layout](http://127.0.0.1:8000/wgpuupload/) exercises padded rows,
  a flipped BGR patch and a destination offset. Expect white, red, green,
  blue, white above white, cyan, magenta, yellow, white.
* [JPEG verification](http://127.0.0.1:8000/wgpujpeg/) reports channel
  differences and CPU fallbacks. Look for `JPEG checks: 0 failed`.
* [Block compression and KTX2](#block-compression-and-ktx2) have separate
  pages for encoding, hardware sampling and each input format.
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
Only the WebGPU demos, WebGPU tests and Compute JPEG need a WebGPU adapter.

### Vector fonts

The [Vulkan](../../examples/vulkan/font.cpp) and [WebGPU](../../examples/webgpu/wgpufont.cpp)
examples use the [same drawing code](../../examples/font_sample.hpp).
Include `<mango/webgpu/font.hpp>` and construct a `webgpu::FontRenderer`
with the device and color attachment format. Pass either backend to the same UI function.

```cpp
void drawTitle(mango::font::TextRenderer& renderer, mango::font::Font face, float height)
{
    mango::font::TextStyle style { .pixelHeight = height };
    auto cursor = renderer.cursorTopLeft(face, 16, 24, style);
    renderer.drawLine(cursor, face, "Office", style);
}
```

Load the same font bytes on both platforms. Call `resize(width, height)`
on the WebGPU renderer when the canvas size changes. Each frame, call
`beginFrame()`, queue text, then call `encode(encoder, view, width, height)`
after drawing the background. The pass loads a single-sample color attachment
and blends over it. Use an opaque UNORM target for comparison with the
desktop example. Submit all layers before the next `beginFrame()`.

Use the default unhinted outlines for smooth fractional zoom. For static
text, Light, Medium and Mono use FreeType grid fitting. The demo embeds
Noto Sans and Great Vibes. Deploy `wgpufont/OFL.txt` with it.

For comparable output, use the same font libraries on both platforms.
`-DLIBRARY_HARFBUZZ=OFF` disables OpenType shaping.
`-DLIBRARY_FREETYPE=OFF` selects stb_truetype without hinting or shaping.

`WebGPUWindow::getContentScale()` reports the backing scale, including the
device texture limit. `setCursorVisible(false)` hides the cursor only over
the canvas without capturing the pointer. The cube demonstrates this during drag.
Try `wgpupointer` for [drag capture and pointer lock](../examples/pointer.md).

### Standalone Compute JPEG comparison

The measured interval starts with JPEG bytes in memory and ends when
`queue.onSubmittedWorkDone()` resolves. Each path creates a new texture.
The page reports warm medians and the first attempt separately. The starting
method rotates each round. The optional GPU pass time excludes upload and
readback. A CPU fallback never counts as a GPU score. The browser may cache
work or apply different orientation and color conversions. Use **Save JSON**
to inspect the individual timings and share a report without the image.

The default is `examples/image/blitter/conquer.jpg`. Choose a baseline
single-scan JPEG to exercise compute. To use another image in the launcher
and the comparison without replacing the codec benchmark fixture, run

```sh
cmake --preset webgpu -DMANGO_WEBGPU_JPEG=/absolute/path/to/scene.jpg
ninja -C build-webgpu server
```

For standalone deployment, serve the contents of
`build-webgpu/site/compute_jpeg/` over HTTPS. The JPEG is a separate
`default.jpg` file. The single-threaded preset is the simplest static build.
The threaded build also requires the isolation headers described below.
The [experimental ES module](../../examples/webgpu/mango-jpeg.js) exports
`createDecoder()`. The returned device owns the GPU textures. Reuse the
decoder, await one request at a time and destroy textures when finished.
The example uses Emdawn's JS handle bridge from the tested SDK.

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

### Browser audio

Link `mango::audio` and include `<mango/audio/audio.hpp>`. Both browser
presets build the desktop mixer. Call `audio::Device::open()` from a click
or key handler on the browser main thread. A successful return starts
asynchronous setup. Inspect `browserStats().state` for Running, Suspended
or Failed. Call `open()` again in a gesture to resume, and `close()` to
stop the context and release its voices.

The [audio mixer](http://127.0.0.1:8000/wgpuaudio/) loops a generated WAV
using `playMusic` and overlays a short PCM effect using `play`. Move the pan
slider, stop and restart. The single-thread build decodes the stream in
chunks as the mixer requests samples. The threaded build uses a decoder
worker per stream, so allow room in the worker pool.

The browser main thread fills three transferable 512-frame stereo buffers
at 48 kHz. The AudioWorklet consumes them without accessing the Wasm heap.
A long main-thread stall can exhaust the queue in either build. The page
shows missing output quanta, queued PCM and browser base latency. These
are separate from physical speaker latency. Serve over HTTPS or localhost.
A restrictive content security policy must allow the blob worklet module.

### Offscreen rendering

Include `<mango/webgpu/render_target.hpp>`. Use `RenderTargetFormat::UNORM8`
for display codes, `SRGB8` for a linear shader with hardware sRGB conversion,
or `Float16` for linear HDR. Resize with the canvas, then record passes
into `view()`. Sample `image()` in a later pass for custom compositing.
The [font demo](../../examples/webgpu/wgpufont.cpp) draws into an offscreen
target and resolves to the canvas. The framebuffer test also exercises this
path with all six pixel layouts.

`resolve(encoder, canvasView, format, options)` fills the destination.
Float16 supports exposure and photographic, Reinhard, ACES or no tone
mapping. Photographic uses a highlight shoulder above 75% of headroom.
Override `WebGPUWindow::preferHDR()` to request extended output. Check
`isHDR()` and set `options.headroom` to zero for extended photographic
output or one for SDR. The HDR example checks PQ and HLG white levels
against 203-nit reference white. The framebuffer test checks the SDR,
sRGB and extended output bytes even on SDR displays.

### Framebuffer

Include `<mango/webgpu/framebuffer.hpp>` for a fixed-resolution CPU drawing
surface. Create the framebuffer once in `onDeviceReady()`. Give `present()`
the current canvas size each frame. It preserves the image aspect ratio
and clears the remaining area to black.

```cpp
using namespace mango::webgpu;

class Display : public WebGPUWindow
{
    std::unique_ptr<Framebuffer> fb;

    void onDeviceReady() override
    {
        fb = std::make_unique<Framebuffer>(device(), format(), 320, 180);
        auto pixels = fb->lock();
        pixels.clear(mango::image::Color(32, 96, 192, 255));
        fb->unlock();
    }

    void onDraw(const wgpu::TextureView& target, double) override
    {
        fb->present(target, width(), height(), Framebuffer::FILTER_NEAREST);
    }
};
```

`lock()` returns a borrowed Mango surface. `unlock()` queues the pixel upload.
Only update the surface when its pixels change. The modes and filter names
match `VulkanFramebuffer`.

| Modes | Surface and presentation |
| --- | --- |
| `RGBA_DIRECT`, `BGRA_DIRECT` | Four 8-bit channels, passed through to the UNORM target. |
| `RGBA_FLOAT`, `BGRA_FLOAT` | Four 32-bit floats. After filtering, RGB is clamped to nonnegative values, multiplied by `setExposure()` and mapped with `x / (1 + x)`. |
| `RGBA_PALETTE`, `BGRA_PALETTE` | One byte per pixel. Set the surface palette before unlocking or call `setPalette()` separately. BGRA swaps the red and blue channels of each entry. |

`FILTER_BILINEAR` interpolates colors after palette lookup and works without
the optional WebGPU float32 filtering feature. For an overlay or another
render pass, call `encode(encoder, target, width, height, filter)` instead
of `present()` and submit the encoder yourself before updating the framebuffer.
The target must be single-sampled and match the format supplied at construction.

[Wobble](../../examples/webgpu/wgpuwobble.cpp) uses the float path.
[Palette cycling](../../examples/webgpu/wgpuframebuffer.cpp) uploads the
index image once, then updates 1 KiB of colors per palette step. Its
startup test reads back all six modes with both filters.

### Texture decoding

Include `<mango/webgpu/texture_decoder.hpp>` and link `mango::webgpu`.
Use `createTexture(device, surface)` for existing pixels. Use
`uploadTexture(queue, texture, surface, x, y)` to update a rectangle. Both
accept Mango surfaces, including cropped views and flipped rows. Uploads
target the base level of an RGBA8 UNORM, RGBA8 sRGB or RGBA16Float texture
with CopyDst usage.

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

Ordinary textures use linear or sRGB RGBA8 according to the header.
For embedded matrix/TRC profiles, the CPU builds the same Little CMS tables
used by Vulkan. A WGSL pass applies them before mip generation. Gray,
complex and high-precision profiles use CPU conversion. Inspect
`icc_present`, `icc_applied` and `icc_compute` on the result. Unusable
profiles can be present without being applied. Explicit gamma, wide-gamut
primaries, PQ and HLG use Mango's shared `image::linearize` conversion to
scene-linear BT.709 RGBA16Float. HDR display mapping happens at resolve.

### Mipmaps

By default, textures have one level. Request a full chain with
`TextureMipmapMode::Clamp` for photographs or `TextureMipmapMode::Tile`
for repeating textures. Both modes generate levels from the decoded base
on the GPU. The request and callback report the chain length in
`info.levels`, including the base and the final 1 × 1 level.

```cpp
using namespace mango::webgpu;

auto request = decoder.decode(bytes, "scene.jpg", callback,
    TextureDecodePath::Compute, TextureMipmapMode::Clamp);
auto asset = decoder.decode(ktxBytes, "terrain.ktx2", callback,
    TextureDecodePath::Blocks, TextureMipmapMode::Source);
auto tile = createTexture(device, surface, wgpu::TextureFormat::RGBA8UnormSrgb,
    TextureMipmapMode::Tile);
```

Clamp uses linear sampling at each destination pixel center. Tile wraps a
triangle filter across opposite edges. sRGB textures are filtered in linear
light. A partial `uploadTexture()` updates level zero only. Recreate the
chain after editing its base. Clamp and Tile decode compressed files to
pixels before generating a new chain.

Use `TextureMipmapMode::Source` to preserve exactly the levels in the file,
including partial chains. A single-level image or Surface stays single-level.
The decoder uploads native blocks when supported and otherwise decodes
each level to pixels. The callback reports the actual format and level count.
An unreadable level fails the request instead of leaving a partial texture.

Use a full texture view and set the sampler's minification, magnification
and mipmap filters to linear. For anisotropic sampling, also set
`maxAnisotropy` above 1. The [browser example](../../examples/webgpu/wgpumipmap.cpp)
shares the [cube geometry and camera](../../examples/mipmap_demo.hpp) with
Vulkan. Its startup test reads back odd-sized reductions, wrapped edges,
sRGB color and alpha.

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

In `wgpuimage`, each path decodes the same JPEG once to warm up, then
runs five sequential requests. Warmup times go to the console only.
The panel reports median timings and divides the total measured megapixels
by the sum of the five image-ready intervals for MP/s. The first compute request
builds pipelines. The decoder retains its scratch buffers and one
intermediate texture for reuse. Every result owns a separate sRGB texture.

* **Decode** uses WebGPU timestamp queries (`gpu_ns`) for the compute pass,
  from Huffman decoding through pixel output. It excludes buffer clears, the
  sRGB copy and readback. Browsers may round timestamps. When queries are
  unavailable, `gpu_ns` is zero and the example omits this measurement.
* **Prepare** measures CPU scan preparation (`prepare_us`).
* **Setup to readback** (`compute_us`) includes pipeline setup, allocation,
  submission, GPU work, the copy and the wait for asynchronous status readback.
  It includes the decode interval.
* **CPU IMAGE:** and **GPU IMAGE:** show time until the texture is ready to render. Both modes time the decode request through
  the result callback, when the next draw on the same queue can sample the
  texture. CPU mode reaches this point after queuing the upload. GPU mode
  waits for verification readback. The time includes the preceding stages and
  excludes file loading, drawing and presentation.

[JPEG verification](http://127.0.0.1:8000/wgpujpeg/) reads back full textures and checks each channel against
the scalar CPU decoder with a tolerance of two levels for color rounding.
It also verifies fallback for progressive and partial-row restart images.

### Block compression and KTX2

Both WebGPU presets build the bundled Basis Universal transcoder. Configure
with `-DIMAGE_FORMAT_KTX2=OFF` to omit it and its example assets.
`WebGPUWindow` requests each optional compression family reported by the
adapter. For a device created elsewhere, query the features enabled when
the device was created. See the [WebGPU BC feature](https://www.w3.org/TR/webgpu/#texture-compression-bc).

```cpp
using TC = mango::image::TextureCompression;
mango::webgpu::TextureCapabilities caps(device);
auto sampled = caps.blockFormat(TC::BC7_UNORM_SRGB);
bool encodable = caps.canEncode(TC::BC7_UNORM_SRGB);
auto target = caps.select(header);
```

* `blockFormat()` returns the WebGPU sampling format or `Undefined`.
  BC includes signed BC4, BC5 and BC6H sampling. ETC2 includes EAC.
  ASTC covers the 2D LDR footprints.
* `basisTargets()` returns a mask of device-compatible Basis targets.
  `select()` checks the image header and prefers BC7, ASTC 4×4, then ETC2
  RGBA for standard LDR Basis files. HDR Basis uses unsigned BC6H. The
  transcode ID and the sampled sRGB or linear format are separate.
* `TextureDecodePath::Blocks` requests native upload of the base level
  by default, or all supplied levels with `TextureMipmapMode::Source`.
  `Compute` also tries this path for compressed images. The CPU extracts
  existing blocks or transcodes Basis into the chosen format. WebGPU
  receives the blocks directly. When sampling is unavailable or mipmaps
  need generating, `Compute` tries GPU expansion into linear RGBA16Float.
  `Decompress` requests that path directly. Unsupported layouts and block
  transforms fall back to CPU pixels. The HDR example resolves an FP16
  scene to extended output or photographic SDR.
* `TextureCompressor::compress(texture)` encodes an existing sampled RGBA8
  texture to BC7, ASTC 4×4 or ETC2 RGBA in device preference order,
  preserving the sRGB or linear format. Pass
  an explicit second argument for another format. The fast WGSL encoders
  cover BC1 (opaque or punch-through), BC2, BC3, unsigned BC4 and BC5,
  unsigned BC6H mode 11, BC7 mode 6, ETC2 RGB, punch-through and RGBA,
  signed and unsigned EAC R/RG and ASTC LDR 4×4. Use RGBA16Float input and explicit
  `TC::BC6H_UF16` for nonnegative HDR without alpha. The encoder returns
  a null texture for unsupported requests, including base dimensions
  that are not multiples of four. Keep the original in that case.
  The encoder preserves every supplied mip level. It repeats edge texels
  to fill partial blocks in smaller levels, including the 1 × 1 tail.

[GPU block codecs](http://127.0.0.1:8000/wgpucodecs/) uses `encodeBlocks`
and `decompress` on raw buffers independently of native texture support.
It compares 14 formats against Mango CPU decoders and reports PSNR on a
64 × 48 gradient plus warm encode time where timestamp queries are available.
EAC and ETC2 alpha use a reduced search to limit GPU time. The
[generator](../../source/mango/webgpu/codecs/generate.py) translates Vulkan
shaders using glslangValidator and naga-cli 31. Normal builds use checked-in WGSL.

Open [ETC1S](http://127.0.0.1:8000/wgpuetc1s/),
[Zstd UASTC](http://127.0.0.1:8000/wgpuuastc/) or
[HDR UASTC](http://127.0.0.1:8000/wgpuhdr/) to inspect the chosen format.
[BC encoding](http://127.0.0.1:8000/wgpubc/) exercises the selection rules
and samples four levels of all 13 BC encoder variants when available.
[JPEG to BC7](http://127.0.0.1:8000/wgpuencode/) decodes the JPEG, generates 12 mip levels and encodes them as BC7 on the GPU.
Its READY time ends at encode submission, when subsequent draws on that
queue can sample the output. It does not measure BC7 GPU execution time.
