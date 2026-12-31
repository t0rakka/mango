# Mango roadmap

## WebGPU

**Experimental, opt-in.** Both presets support offscreen rendering, indexed
framebuffers, GPU texture codecs, color management and audio output. The
local Commando port now runs Classic and Remix in Chromium. It lives in
the separate `retrogames` checkout and uses the same simulation, mixer
and assets as the desktop game.

**Published demos** · [WebGPU](https://liimatta.org/t0rakka-code/mango-webgpu/site/) · [WebGPU with threads](https://liimatta.org/t0rakka-code/mango-webgpu-threads/site/)

Published snapshots can lag behind `main`. Use a local build to test a checkout.

### Next priorities

1. **Finish visual parity.** Compare more fixed scenes, including the intro
   and CRT history. Use the JPEG texture decoder for the title painting
   and port the FP16 laser blur passes.
2. **Profile loading.** Measure peak process memory and first playable frame
   on a cold HTTPS load. Profile the synchronous texture and sound preparation
   stages before moving more work to threads.
3. **Extend gameplay testing.** Run full mission replays in Chromium and
   Firefox, check streamed voices under decode load and verify audible sync.
   Add persistent browser scores.
4. **Exercise recovery beyond forced loss.** Test repeated losses during
   focus changes and adapter request failure. Check other WebGPU clients
   before enabling automatic recovery in them.
5. **Validate on more hardware.** Check native ETC2/EAC and ASTC sampling on
   mobile GPUs, profile encoding on game-sized textures and verify extended
   highlights on a physical HDR display.

### Build and test locally

Activate the [Emscripten SDK](docs/installation/setup-emscripten.md#build-and-serve)
and run one pair of commands from the Mango root. Stop the server with Ctrl+C
before switching presets. Both servers use [port 8000](http://127.0.0.1:8000/).

```sh
# WebAssembly SIMD, no pthreads
cmake --preset webgpu
ninja -C build-webgpu server

# Four pool workers, with cross-origin isolation
cmake --preset webgpu-threads
ninja -C build-webgpu-threads server
```

The presets fetch fmt, Zstd and Little CMS. Emscripten supplies Emdawnwebgpu,
libjpeg, FreeType and HarfBuzz. See the [threaded hosting requirements](docs/installation/setup-emscripten.md#browser-threads)
and [Chromium troubleshooting](docs/installation/setup-emscripten.md#linux-chromium-reports-no-adapter).
The separate `emscripten` and `emscripten-vcpkg` presets target Node.

### Current coverage

| Area | Local check | What to verify |
| --- | --- | --- |
| Window and input | [Indexed cube](http://127.0.0.1:8000/wgpubasic/) | Drag, pause, resize and change focus. Check cursor visibility and the browser console. |
| Framebuffer | [Palette cycling](http://127.0.0.1:8000/wgpuframebuffer/) · [Wobble](http://127.0.0.1:8000/wgpuwobble/) | Follow the white slot around 256 sectors and across the palette strip. Compare nearest and bilinear filtering. Wobble exercises floating-point output. |
| Offscreen rendering | [Vector fonts](http://127.0.0.1:8000/wgpufont/) · [HDR](http://127.0.0.1:8000/wgpuhdr/) | Check animated text, FP16 highlights and the reported output mode. |
| Sprites | [Sky Harbor](http://127.0.0.1:8000/wgpuquads/) | Check movement, mirroring, clipping and translucent draw order. |
| Texture uploads | [Layout](http://127.0.0.1:8000/wgpuupload/) · [PNG](http://127.0.0.1:8000/wgpupng/) | Check padded rows, flipped partial updates and transparency. |
| JPEG | [Verification](http://127.0.0.1:8000/wgpujpeg/) · [Texture](http://127.0.0.1:8000/wgpuimage/) · [Comparison](http://127.0.0.1:8000/compute_jpeg/) | Compare decoded pixels, ICC handling, fallback paths and warm timings. |
| Block compression | [GPU codecs](http://127.0.0.1:8000/wgpucodecs/) · [BC sampling](http://127.0.0.1:8000/wgpubc/) | Compare GPU and CPU results and check the device’s native sampling features. |
| Filtering | [Mipmaps](http://127.0.0.1:8000/wgpumipmap/) | Compare cubes, magnified pixels and the tilted ground plane. Hold Space to slow down. |
| Audio | [Audio mixer](http://127.0.0.1:8000/wgpuaudio/) | Start from a gesture, pan the WAV stream, mix an effect, stop and restart. Watch the underrun counter. |
| Filesystem | [HBS archives](http://127.0.0.1:8000/filesystem_hbs/) · [HBS download](http://127.0.0.1:8000/hbs_fetch/) | Round-trip a Zstd archive and mount a downloaded fixture. |

The launcher also runs the CPU JPEG benchmark, AES, hash, checksum and
compression tests in Web Workers. Interactive demos highlight their keys
in the navigation panel.

### Last verification

- Chromium ran both presets with 12 framebuffer checks, 14 raw block codec
  checks and 13 BC sampling checks passing. Firefox also passed the JPEG,
  BC and raw codec checks in both presets. All 35 native tests passed,
  including a separate hardware run of `vulkan_compress`.
- With native block sampling disabled in Chromium, ETC1S, UASTC and HDR
  UASTC rendered through GPU decompression. The adapter supported BC
  sampling. Native ETC2 and ASTC sampling remain unverified.
- Both browsers streamed audio in both presets. In Chromium, a deliberate
  165 ms main-thread stall exhausted the queue. Playback recovered.
  These were muted browser checks. Speaker latency remains unmeasured.

### Rendering and color

[Framebuffer](include/mango/webgpu/framebuffer.hpp) supports direct, float
and indexed RGBA/BGRA surfaces. The [wheel](examples/webgpu/wgpuframebuffer.cpp)
uploads the index image once and moves the palette by 32 slots per second.
Each step updates 1 KiB.

[RenderTarget](include/mango/webgpu/render_target.hpp) supports UNORM8,
sRGB and FP16. The [resolve checks](examples/webgpu/framebuffer_check.hpp)
read back SDR, sRGB and extended output. The [HDR checks](examples/webgpu/hdr_check.hpp)
verify PQ and HLG white levels relative to 203 nits. Chromium accepted
extended canvas configuration with simulated HDR display capability.

[TextureDecoder](include/mango/webgpu/texture_decoder.hpp) uses the same
ICC matrix and curve tables as Vulkan. A WGSL pass applies them before
mipmap generation. Little CMS handles complex and gray profiles on the CPU.
Wide gamut, PQ and HLG use Mango's shared scene-linear BT.709 conversion.
The [JPEG checks](examples/webgpu/jpeg_check.hpp) matched the Little CMS
reference for the linear RGB and gray fixtures.

### Browser audio

The [AudioWorklet output](source/mango/audio/web_output.hpp) uses three
512-frame stereo buffers at 48 kHz. Both presets refill them from the
main thread. Single-threaded streaming decodes on demand. The threaded
mixer uses a worker per stream. The [mixer demo](examples/webgpu/wgpuaudio.cpp)
reports queued PCM, browser base latency and missing output quanta.
See [browser audio](docs/installation/setup-emscripten.md#browser-audio)
for startup and hosting requirements.

### Font comparison

The [font demo](examples/font_sample.hpp) uses an 18-second cycle from
16 to 128 pixels and back. For a repeatable comparison, render at 1280 × 720
with content and preview scales of 1, using the bundled fonts and an opaque
UNORM8 target. Compare the Vulkan attachment before resolve with the
WebGPU canvas at 0, 3, 5.375 and 9 seconds. Exclude the live timing HUD,
browser focus ring and navigation. The tested Chromium builds differed
by at most one RGB level across x = [2, 1278) and y = [35, 640).

Check the small text at the 64-pixel tile boundaries and compare Light,
Medium and Mono at the same size. These checks caught clipping of fractional
edges and reuse of advances across different hinting modes.

### JPEG compute

The [WGSL decoder](source/mango/webgpu/jpeg_compute.wgsl) shares JPEG scan
preparation and Huffman tables with Vulkan. It uploads compressed scan data,
reconstructs coefficients on the GPU and produces an sRGB texture. In
`wgpuimage`, keys **1** and **2** compare CPU and compute on the same JPEG.
Each path excludes its warmup and reports the median of five runs.
`IMAGE` measures time until the texture is ready to render. GPU decode
time comes from timestamp queries when available. See the
[setup guide](docs/installation/setup-emscripten.md#webgpu-jpeg-decoding).

The [standalone comparison](examples/webgpu/compute_jpeg.html) times Mango
CPU, GPU and two browser paths through the same WebGPU queue completion
point. The GPU timer covers the compute pass. Measure the
remaining cost of texture copies and browser readback separately. Compare
cold startup and warm throughput on a larger set of game assets and adapters.

### Compressed textures

[TextureCapabilities](include/mango/webgpu/texture_compressor.hpp) separates
device sampling, Basis transcode targets and available WGSL encoders.
[wgpuimage](examples/webgpu/wgpuimage.cpp) tests KTX2, JPEG to BC7 and
hardware sampling of [BC encoder](source/mango/webgpu/bc_encode.wgsl)
outputs. See the [setup guide](docs/installation/setup-emscripten.md#block-compression-and-ktx2).
The KTX2 examples use `TextureMipmapMode::Source` to preserve file mip chains.
The BC check reads back authored colors via native blocks, CPU pixels and
forced GPU expansion. `Compute` prefers native sampling and can expand
blocks to linear RGBA16Float when sampling is unavailable.

The [codec check](examples/webgpu/codec_check.hpp) measures PSNR, CPU/GPU
decode agreement and warm encode time on a 64 × 48 gradient. Encoding
covers BC1–7 variants, ETC2, signed and unsigned EAC and ASTC LDR 4×4.
EAC and ETC2 alpha use a reduced search. Check quality on real textures
before tuning further. The [generator](source/mango/webgpu/codecs/generate.py)
translates Vulkan shaders to WGSL. Normal builds use the checked-in shaders.

### Mipmap filtering

[WebGPU](examples/webgpu/wgpumipmap.cpp) and [Vulkan](examples/vulkan/vkmipmap.cpp)
share three views. Keys **1–3** select nine cubes, a 6× magnified view and a
tilted plane split into unfiltered, trilinear and anisotropic strips. The [WebGPU generator](source/mango/webgpu/mipmap.cpp)
supports Clamp and Tile for RGBA8, sRGB and RGBA16Float. The BC encoder
preserves the input chain, including sub-block sizes. The browser checks
read back odd-sized reductions, wrapped edges, sRGB and alpha, and sample
all four levels of a 12 × 8 texture for each supported BC variant.

### Textured quads

[Sky Harbor](examples/webgpu/wgpuquads.cpp) generates a 257-pixel-wide
RGBA atlas and draws an ordered batch of instanced sprites into a 640 × 384
texture. The shader uses integer texel coordinates and nearest presentation.
Arrow keys or dragging move the airship. Space pauses the animation.

The 48-byte instance matches the rectangle, tile and style field offsets of
`Raster::Quad`. The example uses signed source width for mirroring, ARGB
tint and a vertical clip limit. The final depth and under fields are reserved.
A startup readback checks adjacent texels, mirroring, tint, transparent
edges, clipping and translucent draw order. Both browser presets passed
in Chromium at 800 × 540 and 630 × 840.

### Commando integration

The local WebGPU and Vulkan builds share the vector title layout, including
the gold Z and drop shadow. Chromium pixel readback verified both in the
single-threaded build.

From `retrogames/commando`, activate Emscripten and run
`cmake --preset webgpu` followed by `ninja -C build-webgpu server`.
Substitute `webgpu-threads` in both commands for pthreads. The server
target builds the game and packs the local data tree with the native
`mango-compress` tool. See the game's `web/README.md` for controls.

Local Chromium checks on both presets covered the following.

- **Rendering.** Classic uses an indexed framebuffer. Remix sends terrain,
  cover and sprite commands to WGSL. Three 640 × 336 bridge frames matched
  Vulkan byte for byte after channel reordering, before CRT and scaling.
  `?check` repeats the priority check. The player changed zero pixels under
  the bridge and 1,151 on the deck.
- **Loading.** The 60,650,515-byte HBS archive mounted in memory. The Play
  button appeared in about 0.55 s on localhost. Cancellation and a simulated
  HTTP 503 both allowed retry. Wasm heap capacity during play was 192 MiB
  single-threaded and 230 MiB threaded. This excludes browser and GPU memory.
- **Input and audio.** The simulation retains its 20 ms tick. During 36
  direction changes per preset with fire held, median key handling to GPU
  submission was about 15 ms. The muted audio worklet reported zero underruns,
  21.3 ms queued and 10.7 ms base latency. Focus loss cleared keys and
  suspended the audio clock until Resume. Use `?stats` to see these counters.
- **Recovery.** Forcing device destruction during texture upload and during
  play recreated the GPU resources without restarting the game. Clients opt
  in by releasing device resources in `WebGPUWindow::onDeviceLost` and
  returning true. Rebuild them in or after the next `onDeviceReady`.

### Decisions to revisit

- Can asynchronous browser I/O and staged decoding meet loading and audio
  deadlines without pthreads? Measure on the game before changing hosting
  requirements.
- Would a native Dawn target improve shader testing and debugging enough to
  justify another dependency? Browser WebGPU is the current implementation.
- Which operations deserve shared Mango helpers after two clients use them?
  Keep access to the underlying WebGPU objects for specialized pipelines.
