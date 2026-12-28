# Vulkan TextureDecoder

[Documentation](../README.md) · [Image decoding](image.md) · [Image viewer source](../../examples/vulkan/vkimageview.cpp)

Give `mango::vulkan::TextureDecoder` the bytes of a file and a filename. It returns a handle immediately after planning the load. The callback delivers a **sampleable 2D Vulkan image** once the GPU has finished.

The cheapest route depends on what you want to sample. A GPU that understands BC7 can read a DDS texture directly from compressed blocks. Ask for generated mipmaps on the same device and Mango needs writable pixels. That one argument can change the image format, the shader work and the memory footprint.

## Load a texture

Enable `MANGO_BUILD_VULKAN` and link `mango-vulkan`. This small blocking example uses an existing context and allocator. It waits so the input bytes and local callback state stay alive.

```cpp
#include <mango/vulkan/texture_decoder.hpp>

using namespace mango::vulkan;

TextureResult loadTexture(VulkanContext& context,
    Allocator& allocator,
    mango::ConstMemory bytes,
    const std::string& filename)
{
    TextureDecoder decoder(context, allocator);
    TextureResult result;
    auto request = decoder.decode(bytes, filename,
        [&](const TextureResult& ready) { result = ready; },
        TextureMipmapMode::Clamp);

    if (request)
        decoder.wait();
    else
        result.error = request.error;

    return result;
}
```

The filename supplies a format hint. Even `".jpg"` works. Mango also inspects the bytes, so a misleading suffix alone cannot trigger JPEG compute. A zero handle means the request was rejected and no callback will run. For an accepted request, `request.info` is a plan and `request.image` is empty. Allocation happens later so queued requests don't each hold a full image.

Use the **callback's** `result.info` after any fallback. This example creates a sampled view, with a place to use it before cleanup.

```cpp
void inspectTexture(VkDevice device, Allocator& allocator,
    const TextureResult& result)
{
    if (result.status == TextureStatus::Ready)
    {
        VkImageView view = createTextureView(device, result.image, result.info);
        if (view)
        {
            // Bind the view with your sampler. Retire all GPU uses before cleanup.
            vkDestroyImageView(device, view, nullptr);
        }
    }
    if (result.image)
        allocator.destroyImage(result.image);
}
```

`Ready` means all returned levels are in `VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL`. The caller owns any returned allocation, including one delivered with `Failed` or `Cancelled`. Only sample a ready image. Destroy its views first. A persistent decoder can take the image back through `recycleImage(image, info)` instead of `destroyImage()`.

## Keep the render loop moving

In a viewer or engine, keep one decoder alive across loads to reuse pipelines, staging memory and device buffers. Call `process()` on the queue owner each frame. It handles **both** submission and callback delivery. An event-driven application can set `TextureDecoderConfig::wake` to post an event from any thread.

```mermaid
sequenceDiagram
    participant App as Application
    participant CPU as Workers
    participant Owner as Queue owner
    participant GPU as Vulkan queue
    App->>App: decode() checks header and plans output
    App->>CPU: Queue accepted request
    CPU->>CPU: Prepare scan data, blocks or pixels
    CPU-->>Owner: Work ready
    Owner->>GPU: process() records and submits
    GPU->>GPU: Produce base, apply optional ICC, build mips
    GPU-->>Owner: Fence waiter signals completion
    Owner->>App: process() delivers result
```

* Keep the input memory alive until the callback. Copy any result fields you need later. The [viewer](../../examples/vulkan/vkimageview.cpp) keeps files by request handle.
* `decode()`, `pending()` and `cancel(handle)` are thread-safe. Each accepted request gets one callback. After cancellation, Mango lets already submitted GPU work finish before delivering the callback.
* `wait()` pumps the entire decoder. Destruction cancels outstanding requests and drains callbacks, so captured objects must outlive the decoder.
* A raw Vulkan application can supply a physical device, device, queue, family index and allocator. If submissions share a queue lock, `config.submit` must submit with the supplied fence before returning.

## Compressed textures

There are two separate decisions. The container determines which blocks Mango can obtain. The device and requested operations determine whether those blocks can stay compressed.

```mermaid
flowchart TD
    A["DDS, KTX, PVR or KTX2 with GPU blocks"] --> B["Read base level and remove any outer compression"]
    C["Basis ETC1S or UASTC"] --> D["Choose a supported transcode target"]
    D --> E["Transcode base level to blocks"]
    B --> F["Common block path: BC, ETC/EAC, 2D ASTC"]
    E --> F
    F --> G{"Native sampled format and no generated mips?"}
    G -->|Yes| H["block-upload: copy blocks to compressed image"]
    G -->|No| I{"Compute, buffer range and writable format available?"}
    I -->|Yes| J["block-compute: expand directly into an image"]
    I -->|No| K["cpu: decode pixels and upload"]
    D -->|No suitable target| K
    J --> L["Generate requested mip levels"]
    K --> L
    H --> M["Sample compressed blocks"]
    L --> N["Sample pixels"]
```

**Before entering the block path**, Mango checks for resizing, orientation or swizzle transforms, ICC and incompatible color signaling. These can send the file straight to CPU decoding. For instance, a block view that would apply the wrong transfer function would change the sampled colors.

### One entry point for blocks

The [block planner and staging code](../../source/mango/vulkan/texture_decoder.cpp) selects `options.compression` and calls `ImageDecoder::memory(0, 0, 0, options)`. This asks for the first level, depth slice and face. All BC variants reach the same staging code. The container decoder can supply existing blocks, decompress a Zstd-wrapped KTX2 level or transcode Basis data to the chosen block layout.

| Basis input | Target preference among formats advertised by the decoder |
| --- | --- |
| LDR | BC7 → ASTC 4×4 → ETC2 RGBA |
| HDR | BC6H unsigned float → ASTC HDR 4×4 → ASTC HDR 6×6 |

Mango tries the allowed native targets in order, accounting for linear or sRGB sampling, image usage and extent. Set `native_basis_targets` to match the compression features enabled on your logical device. Zero disables native Basis uploads. If none qualify, Mango keeps the first compatible target as input for compute expansion. CPU decoding is the fallback when no usable block route exists.

| Example | What crosses staging | What the shader samples |
| --- | --- | --- |
| BC7 sRGB, native support, `None` | BC7 blocks | BC7 sRGB |
| Same file, `Clamp`, compute available | BC7 blocks | RGBA8 sRGB with generated levels |
| BC5, no native sampling, compute available | BC5 blocks | RGBA16F |
| Unsupported block path, CPU decoder available | Decoded pixels | The CPU color plan's format |

Compute expansion uses RGBA16F for BC4/5, EAC R/RG, BC6H and HDR ASTC. Other supported blocks expand to RGBA8. The staged blocks must fit `maxStorageBufferRange`. Setting `compute = false` still allows native uploads.

## JPEG compute

For an eligible JPEG, the CPU prepares compressed scan data and tables. The GPU does the entropy decoding as well as the inverse discrete cosine transform (IDCT). This avoids uploading a full CPU bitmap.

```mermaid
flowchart TD
    A["JPEG header and color plan"] --> B{"Eligible scan, size and device?"}
    B -->|Yes| C["CPU: extract scan, remove byte stuffing, stage tables and data"]
    C --> D["GPU: find Huffman boundaries and compute offsets"]
    D --> E["GPU: write coefficients and reconstruct DC predictors"]
    E --> F["GPU: inverse quantization, IDCT and color reconstruction"]
    F --> G["RGBA8 storage image"]
    B -->|No| H["CPU: ImageDecoder and staging upload"]
    C -->|Preparation unavailable| H
    G --> I["Color and mipmap stages"]
    H --> I
```

* **File** — Single-scan, 8-bit Huffman JPEGs with grayscale or supported YCbCr sampling can use compute. Progressive, arithmetic, lossless, CMYK and Ultra HDR gain-map JPEGs take the CPU route.
* **Device** — Compute must be enabled on a compute-capable queue with RGBA8 storage support. The default `compute_min_pixels` is 1,048,576 source pixels. A JPEG needing CPU color conversion also takes the CPU route.
* **Size** — If the frame exceeds `maxImageDimension2D`, Mango tries half, quarter and eighth resolution using reduced IDCT on either path. If even the eighth-size frame is too large, it uses CPU scaling. Large coefficient buffers can use buffer device addresses when enabled.
* **Warm-up** — While a shader variant compiles, smaller images can fall back to CPU. Frames of at least 8 million pixels wait to avoid a large temporary bitmap. Set `wait_for_pipelines = true` for repeatable compute benchmarks.

See the [JPEG compute implementation](../../source/mango/vulkan/jpeg_compute.cpp) and [headless benchmark](../../examples/vulkan/vkjpegbench.cpp).

## Color and ICC

The [CPU ImageDecoder](image.md#color-management-and-icc-profiles) leaves ICC conversion to the application. `TextureDecoder` attempts it automatically **before mipmap generation**. File decoding and color conversion can run on different processors.

```mermaid
flowchart TD
    A{"Embedded profile still needs conversion?"} -->|No| B["Use the file color plan"]
    A -->|Yes| C{"RGBA8 sRGB, matrix/TRC profile and compute support?"}
    C -->|Yes| D["GPU: transform the base image in place"]
    C -->|No| E["CPU: attempt color conversion before upload"]
    E -->|Unavailable| F["Keep pixels and report skipped ICC"]
    E -->|Applied| G["Upload converted pixels"]
    D --> H["Build requested mipmaps"]
    B --> H
    F --> H
    G --> H
```

A CPU-decoded PNG can use GPU ICC. Conversely, a JPEG with a profile that needs CPU pixels can move the entire decode to the CPU. Matrix/TRC profiles describe the conversion with a color matrix and per-channel tone curves. Ultra HDR reconstruction already accounts for the SDR base, so Mango skips a second application of its profile.

For ordinary sRGB pixels, `info.image_format` is RGBA8 UNORM so compute can write the encoded values. `info.format` is the sRGB view that converts them to linear light when sampled. **Use `createTextureView()`** to restrict the view to sampled usage. Inheriting storage usage can make the sRGB view invalid.

Wide-gamut primaries, explicit gamma and PQ or HLG can require conversion to scene-linear BT.709 RGBA16F. Linear floating-point inputs can retain half or full precision. Check `info.needs_tonemap` when mapping highlights to the display. The decoder leaves presentation to the renderer.

## Mipmaps

Only the file's base level is used, even for DDS, KTX and PVR files with embedded chains. Select the mode with the fourth argument to `decode()`.

| `TextureMipmapMode` | How Mango builds the image |
| --- | --- |
| `None` (default) | One level. Compatible blocks can stay compressed. |
| `Clamp` | Linear Vulkan blits from each level to the next. Use for ordinary images. |
| `Tile` | Draw each level with a triangle filter that wraps both axes. Opposite edges contribute to the filter for repeating textures. |

```mermaid
flowchart LR
    A["Level 0 · 10×6"] --> B["Level 1 · 5×3"] --> C["Level 2 · 2×1"] --> D["Level 3 · 1×1"]
```

Each step halves both dimensions, rounding down and keeping at least one texel. Mango generates the chain in the same image using `info.image_format`. For RGBA8 sRGB this filters the stored UNORM codes. Set your sampler's maximum LOD high enough to reach `info.levels - 1`.

Both generation modes need a graphics queue. Mango checks blit support for `Clamp` and sampling plus color attachment support for `Tile`. A request that fails these checks returns a zero handle with an error. Choose `None` if a single level is acceptable.

## Read the result

Compare two loads of the same KTX2 with `None` and `Clamp`. Call this helper from the callback to see where the work moved.

```cpp
#include <iostream>

void traceTexture(const TextureResult& result)
{
    const auto& r = result.report;
    std::cout << getString(result.status) << " " << r.decoder
              << " format=" << result.info.format
              << " levels=" << result.info.levels
              << " staged=" << r.staging_bytes
              << " image=" << r.image_bytes
              << " ICC=" << r.icc_handling
              << " callback=" << r.visible_ms << " ms "
              << r.fallback_reason << " " << result.error << '\n';
}
```

| Field | What it tells you |
| --- | --- |
| `info.source_width`, `source_height` versus `info.width`, `height` | File dimensions and actual texture dimensions after fitting. |
| `report.decoder`, `fallback_reason` | Which base path ran and any recorded reason for falling back. |
| `report.block_compression`, `block_format` | Source or transcode target and the blocks actually staged for the GPU. CPU expansion leaves `block_format` undefined. |
| `report.icc_handling`, `icc_applied`, `icc_compute` | Whether color conversion ran and where. |
| `report.staging_bytes`, `image_bytes` | Upload size and image memory requirement. |
| `report.submit_ms`, `ready_ms`, `visible_ms` | Request to submission, submission to fence, and request to callback respectively. Presentation happens separately. |
| `report.gpu_ms` | GPU timestamp duration when available for compute. |

For a queue of large images, tune `prepare_workers` (default 4), `max_concurrent_cpu` (2) and `max_inflight_compute` (6 JPEG slots) separately. Each active JPEG slot can retain buffers sized for its largest frame. Use `stagingStats()` to inspect upload reservations and `trimStaging()` to release idle chunks.

[Public API](../../include/mango/vulkan/texture_decoder.hpp) · [Block shaders](../../source/mango/vulkan/decompress/) · [ICC compute](../../source/mango/vulkan/icc_compute.cpp)
