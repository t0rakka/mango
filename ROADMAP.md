# Mango roadmap

## WebGPU

**Status — experimental.** The browser backend renders textured sprites and vector text. The first full application we want to bring over is
Commando. Its browser port has not started.

### Resume on a new machine

1. Start from the Mango `main` branch. WebGPU is opt-in.
2. Activate Emscripten 7.0.5 and follow the [build instructions](docs/installation/setup-emscripten.md#build-and-serve).
   The preset fetches fmt 12.1.0, Zstd 1.5.7 and Little CMS 2.17, and the SDK supplies Emdawnwebgpu, libjpeg, FreeType and HarfBuzz.
3. From the Mango root, build and serve the graphics examples and the
   [JPEG benchmark](http://127.0.0.1:8000/jpeg_benchmark/).

```sh
cmake --preset webgpu
ninja -C build-webgpu server
```

Open [the cube](http://127.0.0.1:8000/wgpubasic/) and
[Wobble](http://127.0.0.1:8000/wgpuwobble/). Check both before
changing code. Resize to portrait, try a high-DPI display, and check the
browser console for validation errors.

On Arch Linux, Chromium worked with `chromium --enable-features=Vulkan`.
On Linux Mint, Chromium and
Flatpak Chrome 159 initially exposed `navigator.gpu` but returned no adapter.
Both rendered on the RTX 2080 Ti with the switches below. Try normal launch
first. If it fails, check `chrome://gpu` and try a fresh browser profile.
The following command avoids relying on Mint's `--temp-profile` wrapper.

```sh
chromium --user-data-dir="$(mktemp -d)" --enable-features=Vulkan --use-angle=vulkan \
    http://127.0.0.1:8000/wgpubasic/ http://127.0.0.1:8000/wgpuwobble/
```

Those switches affect Chromium's graphics backend. Mango's browser build
still uses WebGPU. See [Linux troubleshooting](docs/installation/setup-emscripten.md#linux-chromium-reports-no-adapter)
for the Flatpak command.

### What works today

| Area | Implementation and evidence |
| --- | --- |
| Browser runtime | [WebGPUWindow](include/mango/webgpu/webgpu.hpp) and [implementation](source/mango/webgpu/webgpu.cpp) handle asynchronous adapter and device requests, canvas configuration, animation frames, resize and device loss reporting. |
| Graphics | [wgpubasic](examples/webgpu/wgpubasic.cpp) ports [vkbasic](examples/vulkan/vkbasic.cpp). It exercises indexed geometry, uniform uploads, depth testing, back-face culling and Mango matrices in WGSL. |
| Textures | [wgpuimage](examples/webgpu/wgpuimage.cpp) uses [TextureDecoder](include/mango/webgpu/texture_decoder.hpp) for CPU JPEG and PNG decoding and optional WebGPU JPEG decoding. It checks flipped partial uploads, format conversion and odd row widths. |
| Fonts | [Vulkan](examples/vulkan/font.cpp) and [WebGPU](examples/webgpu/wgpufont.cpp) share [layout and drawing](include/mango/font/renderer.hpp) and the [animated example](examples/font_sample.hpp). The [WGSL shader](source/mango/webgpu/font.wgsl) integrates quadratic outlines per fragment. |
| Framebuffer | [Framebuffer](include/mango/webgpu/framebuffer.hpp) presents direct, float and indexed RGBA/BGRA surfaces. [Palette cycling](examples/webgpu/wgpuframebuffer.cpp) checks both filters in all six modes. |
| Demos | [wgpuwobble](examples/webgpu/wgpuwobble.cpp) shares the [Wobble renderer](examples/wobble.hpp) with Vulkan. [Sky Harbor](examples/webgpu/wgpuquads.cpp) draws instanced sprites. |
| Regression checks | Captured changing frames at 800 × 540 and 630 × 840 backing resolution. Built desktop `vkbasic` and ran the Node `container` example. These were manual checks. |

The [webgpu preset](CMakePresets.json) selects `MANGO_BUILD_WEBGPU` and
the `mango::webgpu` target. It uses WebAssembly SIMD without pthreads by default. The
`webgpu-threads` preset enables four pool workers and an isolated local server.
Both presets run AES, hash, checksum, JPEG, compression and HBS tests in Web Workers.
The existing `emscripten` and `emscripten-vcpkg` presets target Node
with pthreads and native filesystem access. Preserve both use cases.

The first implementation is in `5e476b2e`. Linux adapter diagnostics followed
in `a7baf62e`. Device loss currently stops the loop.
The cube supports keyboard pause, mouse rotation, cursor visibility and focus changes.
Automatic device recovery remains open.

[RenderTarget](include/mango/webgpu/render_target.hpp) handles offscreen
UNORM8, sRGB and FP16 rendering. The framebuffer example checks resolve
values. The HDR example checks PQ and HLG and chooses extended output or
photographic SDR. Verify actual highlight reproduction on an HDR display.

The [browser audio example](examples/webgpu/wgpuaudio.cpp) exercises
the Mango mixer through an AudioWorklet, including WAV streaming, effects,
panning and underrun counters. Measure end-to-end latency under game load.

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
The separate `wgpujpeg` page checks texture bytes and CPU fallback. See the
[setup guide](docs/installation/setup-emscripten.md#webgpu-jpeg-decoding).

The [standalone comparison](examples/webgpu/compute_jpeg.html) times Mango
CPU, GPU and two browser paths through the same WebGPU queue completion
point. The GPU timer covers the compute pass. Measure the
remaining cost of texture copies and browser readback separately. Evaluate
pipeline prewarming and fewer Huffman synchronization passes against a
larger set of game assets and adapters.

### Compressed textures

[TextureCapabilities](include/mango/webgpu/texture_compressor.hpp) separates
device sampling, Basis transcode targets and available WGSL encoders.
[wgpuimage](examples/webgpu/wgpuimage.cpp) tests KTX2, JPEG to BC7 and
hardware sampling of [BC encoder](source/mango/webgpu/bc_encode.wgsl)
outputs. See the [setup guide](docs/installation/setup-emscripten.md#block-compression-and-ktx2).
The KTX2 examples use `TextureMipmapMode::Source` to preserve file mip chains.
The BC check reads back distinct authored colors on both block and pixel paths.
The [codec check](examples/webgpu/codec_check.hpp) measures quality, decode
agreement and encode time for BC, ETC2, EAC and ASTC via raw GPU buffers.
Test native ETC2 and ASTC sampling on mobile hardware and profile larger assets.
JPEG verification covers the shared ICC tables and Little CMS fallback.

### Mipmap filtering

[WebGPU](examples/webgpu/wgpumipmap.cpp) and [Vulkan](examples/vulkan/vkmipmap.cpp)
share a nine-cube filtering comparison. The [WebGPU generator](source/mango/webgpu/mipmap.cpp)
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

The next renderer work is terrain and cover compositing. Keep client
packing and effects outside the Mango backend.

### Commando integration plan

The paths below are relative to the **separate Commando repository**. These
are planned changes. The first target is a playable browser build using the
same game state, level data, artwork and audio as the desktop version.

1. **Separate presentation from simulation.** In `source/main.cpp` and
   `source/renderer.hpp`, isolate the Vulkan window, context and event loop.
   Select the renderer at build time. Keep `source/raster.hpp`, gameplay and
   scene generation shared. Preserve the 20 ms simulation tick. Test keyboard
   input, focus loss and resuming a suspended tab without a burst of old ticks.
2. **Get the first frame on screen.** Present the classic framebuffer, then
   consume the remix terrain and cover planes and quad batch in WGSL.
   Compare fixed scenes against Vulkan, including bridge occlusion and sprite
   priority. Verify Tab switches modes without resetting game or music state.
3. **Load the real assets.** Keep desktop `data/` and `ninja pack` as the
   asset workflow. Fetch `commando.hbs` relative to the webpage and mount it
   through Mango. Both browser presets now include Zstd and test an in-memory
   HBS mount. The `hbs_fetch` example also verifies a small downloaded fixture.
   Check a full application archive early. Replace the
   executable-path lookup in `source/assets.cpp` and audit `std::async` in
   the renderer and sound bank loader. Keep the intro responsive and gate
   the title on asset readiness. Test failed downloads and peak memory.
4. **Complete the visuals.** Provide a browser path for JPEG title decoding
   and font rendering. Start with CPU decoding and texture upload. Port the
   CRT passes and the FP16 laser glow with SDR resolve. Compare the same
   scenes with effects enabled and disabled.
5. **Connect browser audio.** Open the Mango audio device from a user
   gesture and measure latency and underruns. Test overlapping effects,
   music continuity, focus changes and classic audio.
6. **Test a static deployment.** Load from a subdirectory over HTTPS with a
   cold cache. Check the intro, both modes, gameplay, audio and level changes.
   Record browser and GPU, download size, peak memory and frame times.
   Recheck native Vulkan, Node and the Commando gameplay tests before merging.

### Decisions to revisit

- Can asynchronous browser I/O and staged decoding meet loading and audio
  deadlines without pthreads? Measure on the game before changing hosting
  requirements.
- Would a native Dawn target improve shader testing and debugging enough to
  justify another dependency? Browser WebGPU is the current implementation.
- Which operations deserve shared Mango helpers after two clients use them?
  Keep access to the underlying WebGPU objects for specialized pipelines.
