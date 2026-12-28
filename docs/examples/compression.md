# Compression in Mango

[Documentation](../README.md) · [Examples](examples.md) · [Concurrency](parallel.md) · [Archives and HBS](filesystem.md#compression-levels)

![The LZMA, DEFLATE, Zstd and LZ4 presses compressing stacks of data](../compress.png)

**What should a reader be able to decode independently?** Decide that first.
A file split across a hundred callbacks can still be one compressed object.
A sequence of messages can have a hundred boundaries and still depend on
one shared history.

| Your input | Choose | What the receiver needs |
| --- | --- | --- |
| One complete object | [One-shot compression](#compress-one-object) | One encoded block and room for the original bytes |
| One complete object, written to a sink in pieces | [compressChunks](#deliver-output-in-chunks) | All output bytes in order, passed to the regular decoder |
| A sequence of related messages arriving over time | [StreamEncoder](#keep-history-between-messages) | A matching decoder, ordered messages and their sizes |
| Independently seekable regions | [Independent blocks](#choose-the-boundaries) | A block index and sizes, or a container such as HBS |

```mermaid
flowchart LR
    A["One input"] --> B["compress"] --> C["One output buffer"]
    D["One input"] --> E["compressChunks"] --> F["Span 1 · Span 2 · Span 3"]
    C --> G["decompress"]
    F --> H["Concatenate in order"] --> G
    G --> I["Original bytes"]
```

The C++20 functions below use the public headers directly. The first uses
the built-in LZAV codec. The other two use a build with Zstd enabled.

## Compress one object

Suppose an asset builder already has the complete input. Ask the codec for
an upper bound, allocate once, and keep only the bytes the encoder produced.

```cpp
#include <mango/core/buffer.hpp>
#include <mango/core/compress.hpp>
#include <cstring>

bool round_trip(mango::ConstMemory input)
{
    auto codec = mango::getCompressor("lzav");
    mango::Buffer packed(codec.bound(input.size));
    auto encoded = codec.compress(packed, input, codec.levels().balanced);
    if (!encoded.success)
        return false;

    packed.resize(encoded.size);
    mango::Buffer restored(input.size);
    auto decoded = codec.decompress(restored, packed);
    return decoded.success && decoded.size == input.size &&
           (!input.size || std::memcmp(restored.data(), input.address, input.size) == 0);
}
```

`Buffer` owns its allocation. `Memory` is a writable view and `ConstMemory`
is a read-only view. Passing a buffer to a codec borrows its bytes. The
encoder writes into the supplied storage and reports the number of bytes
written in `CompressionStatus::size`. On failure, inspect `status.info`.

```mermaid
flowchart TB
    A["Original 4,096 bytes"] --> B["bound gives capacity"]
    B --> C["Allocate packed buffer"]
    C --> D["compress returns size 913"]
    D --> E["Keep bytes 0 through 912"]
    D -.-> F["Unused capacity stays out of the file"]
    E --> G["decompress into 4,096 bytes"]
```

The sizes above are illustrative. Store the method, encoded length and
original length alongside an object when the surrounding format does not
already provide them. Validate lengths against the available input and
your application's memory budget before allocating.

### Pick a codec and level

Use `getCompressors()` to list registered methods in this build. A lookup by
name or by `Compressor::Method` throws if the entry is missing. Codec support
depends on build options, and an available decoder can have a disabled
encoder. Check the result of the operation.

- `codec.levels()` reports `minimum`, `maximum`, `fast`, `balanced` and
  `fastDecode`. Levels have codec-specific meanings. Use `levels().clamp(n)`
  if a user preference should be limited to the supported interval.
- Direct calls such as `mango::zstd::compress` are convenient when the
  format is fixed. With a `Compressor` the same call site can select a codec
  at runtime.
- Match the framing expected by the reader. Raw DEFLATE, zlib and gzip
  have different headers and trailers. The direct namespaces are
  `deflate`, `deflate_zlib` and `deflate_gzip`, respectively.

## Deliver output in chunks

A packer may have memory-mapped its input and want to write encoded bytes
directly to a temporary file. `compressChunks` accepts the full input once.
The codec calls your function with output spans during that call.

```cpp
#include <mango/core/compress.hpp>
#include <mango/core/stream.hpp>
#include <atomic>

mango::CompressionStatus write_packed(
    mango::ConstMemory input, mango::Stream& staging,
    std::atomic<size_t>& progress, const std::atomic<bool>& cancel)
{
    auto codec = mango::getCompressor("zstd");
    progress.store(0);
    return codec.compressChunks(input,
        [&](mango::ConstMemory bytes, size_t consumed)
        {
            if (cancel.load())
                return false;
            if (bytes.size && staging.write(bytes) != bytes.size)
                return false;
            progress.store(consumed);
            return true;
        }, codec.levels().balanced, 64 * 1024);
}
```

Use a fresh destination. Publish it only after the call succeeds and any
required flush or close succeeds. Another thread can sample `progress`
or request cancellation. An application that needs a distinct short-write
diagnostic can record it in the callback before returning `false`.

```mermaid
sequenceDiagram
    participant A as Application
    participant C as Compressor
    participant S as Your callback
    participant F as Staging file
    A->>C: compressChunks(input, callback)
    C->>S: Empty span, consumed 32 KiB
    S-->>C: true
    C->>S: Output bytes, consumed 96 KiB
    S->>F: Append bytes
    S-->>C: true
    C->>S: More output, consumed 96 KiB
    alt Continue
        S->>F: Append bytes
        S-->>C: true
        C-->>A: Success and total encoded size
        A->>F: Publish completed output
    else Cancel
        S-->>C: false
        C-->>A: Failed status after cleanup
        A->>F: Discard partial output
    end
```

The notifications above are one possible trace. A codec can buffer input,
split one output window over several calls, or finish without a separate
final notification.

| Value | Meaning |
| --- | --- |
| `bytes` | Borrowed until the callback returns. Write or copy it immediately. An empty span can report progress alone. |
| `consumed` | Cumulative input bytes. Repeated values are valid. Assign it to your progress counter instead of adding it. |
| `status.size` | On success, the total encoded bytes accepted by the sink. |
| `maxChunkSize` | Upper limit on the bytes in one callback. The default is 128 KiB. The example explicitly requests 64 KiB. Zero fails. |

**Cancellation and exceptions.** Returning `false` stops delivery and yields
a failed status. If the callback throws, Mango saves the exception and
rethrows it after codec cleanup. In either case discard partial output.
A cancellation request takes effect when the callback next runs.

### What gets buffered?

```mermaid
flowchart TB
    A["compressChunks"] --> B{"supportsIncrementalOutput()"}
    B -->|Yes| C["Codec emits output as it runs"]
    B -->|No| D["Compress into a temporary buffer sized by bound"]
    C --> E["Split available bytes to the callback limit"]
    D --> E
    E --> F["Call sink and wait for its answer"]
```

The callback limit controls delivery size. For an incremental encoder such
as Zstd, the caller can avoid holding the entire encoded result. A codec
such as LZAV uses a whole-output temporary before the first callback. Both
paths still need the input and codec workspace. A slow sink delays the
call. Fallback encoders can finish all their compression work before the
sink gets a chance to cancel.

### Which thread calls me?

The default overload delivers on the calling thread with an SDK thread
budget of one. The optional fifth argument requests an SDK thread budget
clamped to 1–32. LZMA can use a second thread for match finding. LZMA2 can
use independent blocks with separate dictionaries, trading memory and
potentially compression ratio for throughput. Other codecs ignore the hint.

With SDK threading enabled, callbacks for one call are serialized but may
run on SDK workers. The call waits for completion. Copy data needed by a UI
into an application-owned queue and let the UI thread consume it. Separate
compression calls can invoke their callbacks concurrently.

These SDK workers have a separate budget from [Mango's pool](parallel.md#one-pool-many-submissions).
If you already compress several files at once, measure with one SDK thread
per file before increasing both levels of concurrency.

## Keep history between messages

A live connection might send a new snapshot every frame. Create a pair of
stateful objects once and reuse them for that connection. Each side keeps
its own history of earlier messages.

```mermaid
sequenceDiagram
    participant A as Sender
    participant E as StreamEncoder
    participant D as StreamDecoder
    participant B as Receiver
    A->>E: Snapshot A
    E->>D: Lengths and encoded A
    D->>B: Snapshot A
    Note over E,D: Both sides now have history A
    A->>E: Snapshot B
    E->>D: Lengths and encoded B
    D->>B: Snapshot B
    Note over E,D: B may reference bytes from A
```

The example keeps the transport in memory. The two length variables model
metadata your protocol must carry. Use complete, trusted messages here.

```cpp
#include <mango/core/buffer.hpp>
#include <mango/core/compress.hpp>
#include <cstring>
#include <vector>

bool replay(const std::vector<mango::ConstMemory>& snapshots)
{
    auto sender = mango::zstd::createStreamEncoder();
    auto receiver = mango::zstd::createStreamDecoder();

    for (auto snapshot : snapshots)
    {
        if (!snapshot.size)
            return false;

        mango::Buffer packet(sender->bound(snapshot.size));
        size_t packed_size = sender->encode(packet, snapshot);
        size_t original_size = snapshot.size;

        // A transport sends both lengths and exactly packed_size bytes.
        mango::ConstMemory payload(packet.data(), packed_size);
        mango::Buffer copy(original_size);
        size_t written = receiver->decode(copy, payload);
        if (written != original_size ||
            std::memcmp(copy.data(), snapshot.address, original_size) != 0)
            return false;
    }
    return true;
}
```

The stream interface returns byte counts. Decode the messages in the same
order they were encoded. If a
message goes missing, recover it or restart both ends at an agreed boundary.
A fresh decoder cannot in general resume at a later packet. Each independent
connection needs its own pair. Mango also provides LZ4 stream factories in
builds with LZ4 enabled.

## Choose the boundaries

For random access, compress each region independently and store its offset,
encoded size and original size. The reader can then fetch just the requested
region. The cost is a fresh compression history at each boundary.

```mermaid
flowchart LR
    I["Block index"] --> A["Offset A · sizes"]
    I --> B["Offset B · sizes"]
    I --> C["Offset C · sizes"]
    B --> P["Read encoded B"] --> R["Decode B alone"]
```

[HBS](filesystem.md#compression-levels) already handles block indexing and
can group small files together. For a different use of independent work,
see how [the PNG writer](parallel.md#in-the-png-encoder) compresses segments
concurrently and orders their output.

**Source tour** · [Public interface](../../include/mango/core/compress.hpp) ·
[Codec dispatch and output delivery](../../source/mango/core/compress.cpp) ·
[Round-trip and callback tests](../../tests/core_compress.cpp)
