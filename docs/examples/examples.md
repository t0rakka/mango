<h1><img src="../mango-logo.png" alt="Mango" width="72"/> Examples</h1>

[Installation](../installation/setup.md) · [Documentation](../README.md) · [Project overview](../../README.md)

## Browse the programs

| Source directory | Start with |
| --- | --- |
| [Core](../../examples/misc/) | [Compression](../../examples/misc/compress.cpp) · [Directory and archive listing](../../examples/misc/container.cpp) |
| [Audio](audio.md) | [Play a track](../../examples/misc/audio_play.cpp) |
| [Window input](pointer.md) | [Drag capture and relative motion on Vulkan and WebGPU](../../examples/pointer.cpp) |
| [Images](../../examples/image/) | [Asynchronous decoding](../../examples/image/async_decode.cpp) · [JPEG benchmark](../../examples/image/jpeg_benchmark/jpeg_benchmark.cpp) · [PNG benchmark](../../examples/image/png_benchmark/png_benchmark.cpp) |
| [OpenGL](../../examples/opengl/) | [First window](../../examples/opengl/basic.cpp) · [Image viewer](../../examples/opengl/imageview.cpp) · [Bicubic resizing](../../examples/opengl/bicubic.cpp) |
| [Vulkan](../../examples/vulkan/) | [First window](../../examples/vulkan/vkbasic.cpp) · [Image viewer](../../examples/vulkan/vkimageview.cpp) · [Color quantization](../../examples/vulkan/vkquantize.cpp) |

## Experimental WebGPU examples

[Browser setup](../installation/setup-emscripten.md#webgpu-browser-examples) · [Indexed cube](../../examples/webgpu/wgpubasic.cpp) · [Framebuffer](../installation/setup-emscripten.md#framebuffer) · [Wobble](../../examples/webgpu/wgpuwobble.cpp) · [Sky Harbor](../../examples/webgpu/wgpuquads.cpp) · [Mipmap filtering](../installation/setup-emscripten.md#mipmaps) · [Vector fonts](../installation/setup-emscripten.md#vector-fonts) · [Compute JPEG](../installation/setup-emscripten.md#standalone-compute-jpeg-comparison)

## Build an example

From the repository root, configure the build and select a target by name.

```sh
cmake -S . -B build -DMANGO_BUILD_EXAMPLES=ON
cmake --build build --target container
./build/examples/misc/container examples/misc
```

With Ninja, the executable is in `build/examples/misc/`. Other targets include
`compress`, `async_decode` and `jpeg_benchmark`. OpenGL examples require the
OpenGL module. Vulkan examples require both Vulkan and window support.

## Code examples

[Memory and byte order](memory.md) · [Queue lifetimes](parallel.md#keep-data-alive-across-jobs) · [Directory traversal](filesystem.md#walk-a-directory-tree) · [Decoding into an atlas](image.md#format-conversion-and-target-surfaces)

## Follow one asset through Mango

A PNG inside a ZIP has two layers of compression. The filesystem handles the
archive entry. The image decoder then interprets the PNG bytes. If you're
loading a texture, you can stop at the bitmap without choosing either codec
yourself.

```mermaid
flowchart LR
    A["assets.zip"] --> B["Path indexes entries"]
    B --> C["File exposes PNG bytes"]
    C --> D["Image decoder"]
    D --> E["Bitmap owns pixels"]
```

```cpp
#include <mango/filesystem/filesystem.hpp>
#include <mango/image/image.hpp>

int texture_width()
{
    mango::filesystem::Path assets("assets.zip/");
    mango::filesystem::File file(assets, "textures/sky.png");
    mango::image::Bitmap sky(file);
    return sky.width;
}
```

To try it, put a PNG at `textures/sky.png` inside `assets.zip` in your
working directory. Reuse `assets` to open more entries. For fine-grained
control, follow [the decoder callback](image.md#asynchronous-decoding)
or see [how the PNG writer orders work](parallel.md#in-the-png-encoder).

## Vulkan rendering

* [Wobble](../../examples/vulkan/wobble.cpp) renders three retro effects on the CPU at 512×288. Vulkan tone maps the floating-point framebuffer and scales it with nearest-neighbor sampling. Press **1–3** to pick a scene, **A** to resume cycling, **Space** to pause or **F** for fullscreen.
* [Image viewer](../../examples/vulkan/vkimageview.cpp) loads textures asynchronously. The [TextureDecoder guide](texture_decoder.md) explains how to integrate it into a render loop.
* [Supercompression](../../examples/vulkan/supercompression.cpp) and [JPEG benchmark](../../examples/vulkan/vkjpegbench.cpp) exercise texture loading with different inputs.
* [Font rendering](../../examples/vulkan/font.cpp) shows how `FontRenderer` scales vector outlines and handles hinting and OpenType ligatures.

![Scaled text and ligatures in the Vulkan font example](../vulkan-font-2.png)
