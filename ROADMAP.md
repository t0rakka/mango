# Mango roadmap

## WebGPU

**Status — experimental.** Three graphics examples run in a browser. The next step is
a textured 2D batch. The first full application we want to bring over is
Commando. Its browser port has not started.

Work on `experimental/webgpu` in the Mango repository. Keep the desktop Vulkan
backend working throughout. The plan is to merge after the browser backend
has proved itself in an application and the API has had a review.

### Resume on a new machine

1. From a Mango clone, run `git fetch origin` and `git switch experimental/webgpu`.
   Confirm the branch with `git status -sb`. The original development machine
   used a separate Git worktree. Its directory layout is optional.
2. Activate Emscripten 7.0.5 and follow the [build instructions](docs/installation/setup-emscripten.md#build-and-serve).
   The preset fetches fmt 12.1.0 and Zstd 1.5.7, and the SDK supplies Emdawnwebgpu and libjpeg.
3. From the Mango root, build and serve the graphics examples and the
   [JPEG benchmark](http://127.0.0.1:8000/jpeg_benchmark/).

```sh
cmake --preset webgpu
ninja -C build-webgpu server
```

Open [the cube](http://127.0.0.1:8000/wgpubasic/) and
[the oscilloscope](http://127.0.0.1:8000/wgpuwobble/). Check both before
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
| Compute | [wgpuwobble](examples/webgpu/wgpuwobble.cpp) ports [wobble](examples/vulkan/wobble.cpp). A compute pass updates a persistent 360 × 200 phosphor buffer. A render pass draws the trace and CRT grid. |
| Regression checks | Captured changing frames at 800 × 540 and 630 × 840 backing resolution. Built desktop `vkbasic` and ran the Node `container` example. These were manual checks. |

The [webgpu preset](CMakePresets.json) selects `MANGO_BUILD_WEBGPU` and
the `mango::webgpu` target. It uses WebAssembly SIMD without pthreads by default. The
`webgpu-threads` preset enables four pool workers and an isolated local server.
Both presets run AES, hash, checksum, JPEG, compression and HBS tests in Web Workers.
The existing `emscripten` and `emscripten-vcpkg` presets target Node
with pthreads and native filesystem access. Preserve both use cases.

The first implementation is in `5e476b2e`. Linux adapter diagnostics followed
in `a7baf62e`. Device loss currently stops the loop.
The cube supports keyboard pause, mouse rotation and focus changes.
Automatic recovery and audio output remain open.

### JPEG compute

The [WGSL decoder](source/mango/webgpu/jpeg_compute.wgsl) shares JPEG scan
preparation and Huffman tables with Vulkan. It uploads compressed scan data,
reconstructs coefficients on the GPU and produces an sRGB texture. In
`wgpuimage`, keys **1** and **2** compare CPU and compute on the same JPEG.
Key **5** checks texture bytes and CPU fallback. See the
[setup guide](docs/installation/setup-emscripten.md#webgpu-jpeg-decoding).

Next, measure time to first usable texture on both paths with the same queue
completion point. The GPU timer covers the compute pass. Measure the
remaining cost of texture copies and browser readback separately. Evaluate
pipeline prewarming and fewer Huffman synchronization passes against a
larger set of game assets and adapters.

### Compressed textures

[TextureCapabilities](include/mango/webgpu/texture_compressor.hpp) separates
device sampling, Basis transcode targets and available WGSL encoders.
[wgpuimage](examples/webgpu/wgpuimage.cpp) tests KTX2, JPEG to BC7 and
hardware sampling of [BC encoder](source/mango/webgpu/bc_encode.wgsl)
outputs. See the [setup guide](docs/installation/setup-emscripten.md#block-compression-and-ktx2).
Further work includes measuring encoding quality and GPU time, testing
ETC2 and ASTC hardware, adding compressed mip chains and porting additional
Vulkan compute codecs and ICC conversion.

### Next milestone — textured quads

**Start here after the Arch smoke test.** Add a small standalone example in
[examples/webgpu](examples/webgpu/) and register it in the example CMake file
in the `webgpu_examples` list. Use a generated RGBA atlas so this test can run
from a clean Mango checkout without game assets or a decoder.

- [ ] Upload a texture with a deliberately odd row width. Exercise nearest
      sampling, transparent edges and two adjacent tiles with contrasting colors.
- [ ] Draw instanced quads from a storage buffer. Compare the layout against
      Commando's 48-byte `Raster::Quad`. Test clipping, horizontal flips,
      tint, draw order and overlapping translucent sprites.
- [ ] Render to a 640 × 384 offscreen texture and present it at several
      canvas sizes. Check for texture bleed and aspect distortion on resize.
- [ ] Add a deterministic frame check for tile edges, alpha and overlap.
      Confirm the canvas contains the expected pixels. During initial testing
      a headless compositor accepted submissions but produced blank frames.

Keep game-specific packing and effects in the client. Promote reusable
texture and render-target operations into Mango as the example demonstrates
what callers need.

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
5. **Add browser audio in Mango.** Reuse the mixer and feed PCM to Web Audio.
   Prototype an AudioWorklet, account for user-gesture startup and sample
   rates, and measure latency and underruns. Test overlapping effects,
   music continuity, focus changes and classic audio. Keep the deployment
   requirements explicit if shared memory or workers become necessary.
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
