<h1><img src="../mango-logo.png" alt="logo" width="80"/> mango::image</h1>


The mango::image system provides comprehensive image loading, decoding, and manipulation capabilities. It supports a wide range of formats from simple bitmaps to complex block-compressed textures, with advanced features like asynchronous decoding and format conversion.

### Image Format System

At the heart of the image system is the flexible `Format` class that describes pixel layouts, color spaces, and data types. Unlike simple pixel format enums, mango's `Format` class provides precise control over:

- **Bit depth**: 8, 16, 32, or 64 bits per pixel
- **Data type**: UNORM (unsigned normalized), SNORM (signed normalized), UINT, SINT, FLOAT16, FLOAT32, FLOAT64
- **Component order**: RGBA, BGRA, RGB, BGR, and many other arrangements
- **Component sizes**: Precise bit allocation for each color channel
- **Special flags**: Luminance, indexed, linear color space, premultiplied alpha

```cpp
// Standard 32-bit RGBA format
Format rgba32(32, Format::UNORM, Format::RGBA, 8, 8, 8, 8);

// 16-bit BGR format (5-6-5)
Format bgr16(16, Format::UNORM, Format::BGR, 5, 6, 5, 0);

// 64-bit float RGBA
Format rgba64f(64, Format::FLOAT16, Format::RGBA, 16, 16, 16, 16);

// Luminance with alpha
LuminanceFormat la16(16, Format::UNORM, 8, 8);
```

### Indexed/Palette Support

Mango provides first-class support for indexed color formats through the `IndexedFormat` class and `Palette` system:

```cpp
// Create indexed format (8-bit indices)
IndexedFormat indexed8(8);

// Create palette with 256 colors
Palette palette(256);
palette[0] = Color(255, 0, 0, 255);    // Red
palette[1] = Color(0, 255, 0, 255);    // Green
palette[2] = Color(0, 0, 255, 255);    // Blue
// ... more colors

// Create indexed surface
Surface indexed_surface(width, height, indexed8, stride, data);
indexed_surface.palette = &palette;
```

The system automatically handles palette resolution when converting between indexed and RGBA formats:

```cpp
// Convert indexed to RGBA
Surface rgba_surface(width, height, Format(32, Format::UNORM, Format::RGBA, 8, 8, 8, 8));
resolve(rgba_surface, indexed_surface); // Automatically applies palette
```

### Low-Level Decoding

The foundation of mango's image system is the `ImageDecoder` class, which provides direct access to decoding facilities:

```cpp
// Create decoder from memory
ConstMemory memory = file;
ImageDecoder decoder(memory, ".png");

if (decoder.isDecoder())
{
    // Get image header without decoding
    ImageHeader header = decoder.header();
    printLine("Image: {}x{}", header.width, header.height);
    printLine("Format: {} bits", header.format.bits);
    
    // Allocate target surface
    const size_t stride = header.width * header.format.bytes();
    std::vector<u8> buffer(header.height * stride);
    Surface surface(header.width, header.height, header.format, stride, buffer.data());
    
    // Decode with options
    ImageDecodeOptions options;
    options.simd = true;        // Enable SIMD acceleration
    options.multithread = true; // Enable multi-threading
    
    ImageDecodeStatus status = decoder.decode(surface, options);
    if (status.success)
    {
        printLine("Decoded successfully");
    }
}
```

### Format Conversion and Target Surfaces

Mango provides sophisticated format conversion through the `DecodeTargetBitmap` class, which handles cases where the target format differs from the source:

```cpp
// Target surface in different format
Surface target(width, height, Format(32, Format::UNORM, Format::BGRA, 8, 8, 8, 8));

// Create decode target that handles format conversion
DecodeTargetBitmap decode_target(target, header.width, header.height, header.format);

// Decode directly to target (with automatic conversion)
ImageDecodeStatus status = decoder.decode(decode_target, options);

// Resolve any temporary buffers
decode_target.resolve();
```

### Block-Compressed Texture Formats

Mango supports a wide range of block-compressed texture formats through the `TextureCompression` system:

```cpp
// Supported formats include:
// - DXT1, DXT3, DXT5 (BC1, BC2, BC3)
// - BC4, BC5, BC6H, BC7
// - ASTC (various block sizes)
// - ETC1, ETC2
// - PVRTC

// Decompress block-compressed texture
TextureCompression compression(TextureCompression::BC1);
Surface decompressed(width, height, Format(32, Format::UNORM, Format::RGBA, 8, 8, 8, 8));

TextureCompression::Status status = compression.decompress(decompressed, compressed_data);
if (status.success)
{
    printLine("Decompressed {}x{} texture", width, height);
}
```

### Asynchronous Decoding

For large images or real-time applications, mango provides asynchronous decoding with progress callbacks:

```cpp
// Create decoder
ImageDecoder decoder(file, filename);

if (decoder.isAsyncDecoder())
{
    // Allocate target bitmap
    ImageHeader header = decoder.header();
    Bitmap bitmap(header);
    
    // Progress callback
    auto callback = [](const ImageDecodeRect& rect) {
        float percent = rect.progress * 100.0f;
        printLine("Decoding: {:.1f}% - region ({}, {}) {}x{}", 
                  percent, rect.x, rect.y, rect.width, rect.height);
    };
    
    // Launch async decoding
    ImageDecodeFuture future = decoder.launch(callback, bitmap);
    
    // Do other work while decoding...
    
    // Wait for completion
    ImageDecodeStatus status = future.get();
    if (status.success)
    {
        printLine("Async decoding completed");
    }
    
    // Optionally cancel if needed
    // decoder.cancel();
}
```

### SIMD and Multi-threading Configuration

Mango automatically detects and utilizes SIMD instructions and multi-core CPUs:

```cpp
ImageDecodeOptions options;

// Enable SIMD acceleration (SSE, AVX, NEON, etc.)
options.simd = true;

// Enable multi-threading (uses ThreadPool)
options.multithread = true;

// Decode with optimized settings
ImageDecodeStatus status = decoder.decode(surface, options);
```

The system automatically:
- Detects available SIMD instruction sets
- Configures optimal inner loops for the target CPU
- Distributes work across available CPU cores
- Handles thread synchronization and memory management

### Convenient Bitmap Class

For most use cases, the `Bitmap` class provides a convenient high-level interface that handles all the complexity:

```cpp
// Simple loading - automatic format detection
Bitmap bitmap("image.png");

// Load with specific format conversion
Bitmap bitmap_rgba("image.jpg", Format(32, Format::UNORM, Format::RGBA, 8, 8, 8, 8));

// Load from memory
ConstMemory memory = file;
Bitmap bitmap_mem(memory, ".png");

// Load with options
ImageDecodeOptions options;
options.simd = true;
options.multithread = true;
Bitmap bitmap_opt("large_image.tiff", options);
```

The `Bitmap` class automatically:
- Creates the appropriate `ImageDecoder`
- Allocates memory for the decoded image
- Handles format conversion if needed
- Manages palette data for indexed images
- Provides RAII cleanup

### Advanced Surface Types

Mango provides specialized surface types for different use cases:

```cpp
// TemporaryBitmap - automatic format conversion
Surface source(width, height, some_format);
TemporaryBitmap temp(source, Format(32, Format::UNORM, Format::RGBA, 8, 8, 8, 8));
// temp is now in RGBA format, conversion only happens if needed

// LuminanceBitmap - grayscale conversion
LuminanceBitmap gray(source, true); // true = include alpha

// QuantizedBitmap - color quantization for indexed formats
QuantizedBitmap indexed(source, 0.8f, true); // quality, dithering
```

### Color Management and ICC Profiles

Mango supports ICC color profiles for accurate color reproduction:

```cpp
// Load ICC profile
filesystem::File icc_file("DisplayP3-v2-micro.icc");
ConstMemory icc_data = icc_file;

// Encode with ICC profile
ImageEncodeOptions encode_options;
encode_options.icc = icc_data;
bitmap.save("output.jpg", encode_options);

// Read ICC profile from image
ImageDecoder decoder("image.png");
ConstMemory icc_profile = decoder.icc();
if (icc_profile.size > 0)
{
    printLine("Image contains ICC profile: {} bytes", icc_profile.size);
}
```

### Performance Features

Mango's image system is designed for high performance:

- **Zero-copy decoding**: When possible, decoders write directly to the target surface
- **SIMD acceleration**: Optimized inner loops for all major CPU architectures
- **Multi-threading**: Automatic work distribution across CPU cores
- **Memory mapping**: Efficient file access for large images
- **Format specialization**: Dedicated code paths for common formats
- **Block compression**: Hardware-accelerated texture decompression

The system automatically chooses the fastest available path for each operation, whether it's direct memory access, SIMD-optimized conversion, or multi-threaded processing.

### Library comparisons

Reference numbers from the image codec benchmarks (your mileage may vary). Reproduce with the tools under `tools/` and `examples/image/` when those targets are enabled in your build.

#### PNG

```
CPU: 11th Gen Intel(R) Core(TM) i7-11800H @ 2.30GHz
Image: 2560 x 1600 (3531 KB)
---------------------------------------------------
           decode(ms)  encode(ms)   size(KB)
---------------------------------------------------
libpng:         57.3       820.5       2843
lodepng:       105.0       722.6       2624
stb:            48.6       562.4       3864
spng:           37.7       215.9       3232
fpng:            N/A        46.0       3715
wuffs:          23.9         N/A          0
mango:           3.2        57.2       3531
```

```
CPU: 11th Gen Intel(R) Core(TM) i7-11800H @ 2.30GHz
image: 4833 x 5875 (33598 KB)
---------------------------------------------------
           decode(ms)  encode(ms)   size(KB)
---------------------------------------------------
libpng:        379.5     14051.3      28180
lodepng:       900.9      4953.5      26318
stb:           407.2      5249.0      45144
spng:          296.6      2424.7      34083
fpng:            N/A       341.0      36958
wuffs:         165.9         N/A          0
mango:          53.7       287.0      33598
```

#### JPEG

```
CPU: Intel Core i9 8950HK @ 2.90GHz
image: 5184 x 3456 (12652 KB)
-----------------------------------------------------
            decode(ms)    encode(ms)   size(KB)
-----------------------------------------------------
libjpeg:        197.8          70.1       6677
stb:            300.7        1090.9      16784
toojpeg:          N/A         292.6       5370
wuffs:          185.9           N/A          0
mango:           23.3          18.5       6925
```

```
CPU: Intel Core i9 8950HK @ 2.90GHz
image: 2560 x 1600 (683 KB)
-----------------------------------------------------
            decode(ms)    encode(ms)   size(KB)
-----------------------------------------------------
libjpeg:         32.9          16.3        678
stb:             54.8         118.9       1607
toojpeg:          N/A          64.2        618
wuffs:           29.4           N/A          0
mango:            3.2           4.3        699
```


### Encoder effort

`ImageEncodeOptions::compression` and `mango-image-encoder --compression`
use PNG libdeflate levels 0–12, PNG zlib levels 0–9, JPEG XL effort 1–10
or WebP2 effort 0–6. Values clamp to the selected backend. PNG 0 requests stored blocks. For levels 1–9, 32/64-bit pixels
use fixed-speed fpng. Levels 10–12 select serial libdeflate when available. Decoder compression selects GPU texture formats.
