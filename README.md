<h2><img src="docs/mango-logo.png" alt="logo" width="80"/> MANGO - building blocks for your imagination.</h2>


[![CI](https://github.com/t0rakka/mango/actions/workflows/ci.yml/badge.svg?branch=main)](https://github.com/t0rakka/mango/actions/workflows/ci.yml)

#### [Installation](docs/installation/setup.md) · [Documentation](docs/README.md) · [Examples](docs/examples/examples.md) · [Roadmap](ROADMAP.md)

**Live demos** · [WebGPU](https://liimatta.org/t0rakka-code/mango-webgpu/site/) · [WebGPU (threaded)](https://liimatta.org/t0rakka-code/mango-webgpu-threads/site/)

---

## What is MANGO?

MANGO is a **C++20 foundation framework** for image processing, file I/O and graphics. Use a single codec or combine the pieces. You can open a JPEG inside a ZIP, decode it in the background and hand it to Vulkan as a texture.

Choose the codecs you need and add optional modules for windowing, OpenGL, Vulkan or 3D import. The [installation guide](docs/installation/setup.md) covers build options and CMake integration.

---

## Quick start

![MANGO getting started — clone, configure, build](docs/getting-started-cheatsheet.png)

```bash
git clone https://github.com/t0rakka/mango.git
cd mango
cmake --preset default
cmake --build build
```

---

## Features

### Filesystem

Open archives like directories. Keep a `Path` around to reuse the archive index across reads.

```cpp
Path path("data.zip/");
File file(path, "images/test.png");
```

[Filesystem examples](docs/examples/filesystem.md) cover ZIP, RAR, 7z, ISO, HBS and nested archives.

---

### Images

![Image decoding](docs/decoding.jpg)

Inspect headers, decode into your own pixel layout or process regions as they arrive. MANGO supports ICC color management, **HDR PNG** and **Ultra HDR JPEG**.

For GPU textures, [Vulkan TextureDecoder](docs/examples/texture_decoder.md) accelerates JPEG decoding, keeps compatible blocks compressed and generates mipmaps on request.

[Image decoding and encoding](docs/examples/image.md) · [Image examples](examples/image/)

---

### Math & SIMD

Write vector expressions like `a.xyyz + b.xywz` in C++20. The [math library](include/mango/math/) includes matrices, quaternions, cameras and geometry helpers, backed by [SIMD](include/mango/simd/) implementations for NEON, SSE and AVX.

---

### Compression & encryption

Switch between Deflate, Zstd, LZ4 and other codecs through a [common compression API](docs/examples/compression.md). Compress a buffer in one call, receive chunks through callbacks or keep a stream open. MANGO also provides checksums, hashes and hardware-accelerated AES.

---

### Concurrency

Run parallel loops, queue work in order or express dependencies as a task graph. The [concurrency guide](docs/examples/parallel.md) follows a PNG encoder from parallel compression to ordered writes on a shared thread pool.

---

### Vulkan — glyph rendering *(optional module)*

![Vulkan font rendering — ligatures and scaled text](docs/vulkan-font-2.png)

Vulkan and WebGPU draw text from the same vector outlines. The [desktop](examples/vulkan/font.cpp) and [browser](examples/webgpu/wgpufont.cpp) examples share [drawing code](examples/font_sample.hpp) for real-time scaling, hinting and OpenType ligatures.

---

### Built with MANGO

**[iFap](https://github.com/t0rakka/ifap)** is an HDR image viewer with background decoding, Vulkan output and direct browsing inside archives and comic packs.

[![iFap — HDR image viewer](docs/app-ifap.jpg)](https://github.com/t0rakka/ifap)

**[Amber](https://github.com/t0rakka/amber)** browses, creates, verifies and extracts HBS, ZIP and 7z archives. It uses MANGO to process HBS blocks in parallel.

[![Amber archive manager](docs/app-amber.jpg)](https://github.com/t0rakka/amber)

**[HDR Shadertoy](https://github.com/t0rakka/HDRShadertoy)** runs Shadertoy-style effects in Vulkan compute shaders and maps the floating-point output to HDR or SDR displays.

[![HDR Shadertoy](docs/app-shadertoy.png)](https://github.com/t0rakka/HDRShadertoy)

---

<div align="center">

### [Discord](https://discord.gg/E2xuXbK9Kf)

</div>
