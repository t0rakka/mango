<h1><img src="../mango-logo.png" alt="logo" width="80"/> mango::filesystem</h1>


[Documentation](../README.md) · [Examples](examples.md) · [Compression](compression.md) · [Images](image.md)

![RAR, ZIP and ISO files opening onto memory-mapped data](../filesystem.png)

### Basic File Access

Open a file in a directory or inside an archive with the same interface.
The examples use `<mango/filesystem/filesystem.hpp>` and the
`mango::filesystem` namespace.

```cpp
File local("test.txt");
File archived("foo.zip/test.txt");
```

### How Container Access Works

Mango separates the path from the leaf name. A mapper handles each layer
of the path. For a ZIP entry the archive index tells the mapper where the
payload starts and how it was stored.

```mermaid
flowchart TB
    A["foo.zip/test.txt"] --> B["Native filesystem opens foo.zip"]
    B --> C["ZIP mapper looks up test.txt"]
    C --> D{"Entry storage"}
    D -->|Stored| E["View into archive bytes"]
    D -->|Compressed| F["Decode entry into owned storage"]
    E --> G["File exposes ConstMemory"]
    F --> G
```

`ConstMemory bytes = archived;` borrows the result. Keep the `File` alive
while reading that view. Nested paths such as `disc.iso/assets.zip/sky.png`
repeat the lookup for each container. The final bytes can go straight to
[an image decoder](image.md#low-level-decoding).

### Optimized Container Access with Path

When accessing many files from the same container, you can create a permanent interface called `Path`. This is different from `std::filesystem::path` (which just expresses filenames) - our `Path` is a data provider abstraction. This design predates C++17's `std::filesystem`, hence the potentially confusing name.

```cpp
Path path("foo.zip/");
File file(path, "test.txt");
```

Reuse the parent mapper and archive index when opening several entries. A child path can open another archive inside its parent.

```cpp
Path pathA("foo.zip/");
Path pathB(pathA, "bar/");
File file(pathB, "test.txt");
```

### Walk a directory tree

Pass the current `Path` into each recursive call to reuse the parent mapping.
This counts files under a directory or inside an archive you opened explicitly.

```cpp
size_t countFiles(const Path& parent)
{
    size_t count = 0;
    for (const auto& entry : parent)
    {
        if (!entry.isDirectory())
            ++count;
        else if (!entry.isContainer())
            count += countFiles(Path(parent, entry.name));
    }
    return count;
}
```

For example, `countFiles(Path("assets.zip/"))` descends into ordinary
folders and skips the virtual directories for nested archives. Opening
every nested container can keep several decompressed archives in memory
at once. To read a file's contents directly, pass the `File` to a
[binary record reader](memory.md#read-a-record) or an image decoder.

### Native Filesystem Integration

Even when creating a `File` object without a container in the path, there's still an OS native data provider path created internally:

```cpp
File file("test.txt");

// Equivalent to:
Path path("./");
File same_file(path, "test.txt");
```

Both work identically internally - a `File` always has a `Path` as its data provider. In these examples, the data provider is the OS native filesystem implementation.

### Memory-Based Containers

The `Path` doesn't have to be a file; it can be a block of memory. This feature was created to support Windows Resource Files (.rc):

```cpp
ConstMemory memory(data, size);
Path path(memory, ".zip"); // Treats memory as a zip file
File file(path, "test/flower.jpg");
```

### Advanced Features

- **AES Decryption**: Supported for zip containers
- **Custom Container Format**: The "hbs" format is optimized for multi-core CPUs
  - Larger files are compressed as blocks for parallel processing
  - Small files are combined into macroblocks for efficiency
  - LRU caching prevents redundant decompression of macroblocks

### Compression levels

Run `mango-compress` without arguments to list installed codecs, inclusive ranges
and balanced defaults. For example, `mango-compress --method zstd --level 2 silesia/`
uses native Zstd level 2. Level 0 with Zstd selects raw HBS storage. Use
`--method none` for direct storage regardless of the previous codec.
The CLI rejects out-of-range values. In C++, use `getCompressor(name).levels()`
for `minimum`, `maximum`, `fast`, `balanced` and `fastDecode`. See
`mango/core/compress.hpp` for codec-specific memory and effort settings.

HBS encodes independent blocks with whole-buffer calls. Stored files stay
contiguous and avoid the split-file trial pass. For incremental output use
`compressChunks` and check `supportsIncrementalOutput()` before relying on
bounded output buffering. The default callback span limit is 128 KiB. See [how callbacks deliver bytes](compression.md#deliver-output-in-chunks).

### Historical performance benchmarks

These measurements predate native levels and use the former scale.

#### Silesia Test Suite (202.1 MB)

**Traditional zip:**
```bash
> time zip test.zip -r silesia/
3.98 user 0.05s system 98% cpu 4.041 total
```

**Mango hbs:**
```bash
> mango-compress --method zlib --level 4 silesia/
Compressed: 202.1 MB --> 66.3 MB (32.8%) in 0.12 seconds (deflate.zlib-4, 1710 MB/s)
```

Mango is over 30x faster while achieving the same compression ratio (~66 MB).

#### Different Compression Methods

```bash
Compressed: 202.1 MB --> 104.3 MB (51.6%) in 0.04 seconds (lz4-5, 5174 MB/s)
Compressed: 202.1 MB --> 62.2 MB (30.8%) in 0.07 seconds (zstd-2, 2915 MB/s)
Compressed: 202.1 MB --> 49.0 MB (24.3%) in 3.05 seconds (lzma2-10, 67 MB/s)
```

#### Large Dataset (11,027 files, 7.5 GB)

**Mango:**
```bash
Compressed: 7584.1 MB --> 5637.8 MB (74.3%) in 3.54 seconds (zstd-2, 2195 MB/s)
```

**Traditional zip:**
```bash
> zip foo.zip -r ~/data/  165.47s user 2.60s system 98% cpu 2:50.00 total
```

Mango compresses in 3.5 seconds vs. 3 minutes with zip, while also providing faster data access through better CPU utilization.
