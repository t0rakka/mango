<h1><img src="mango-logo.png" alt="Mango" width="72"/> Documentation</h1>

[Installation](installation/setup.md) · [Examples](examples/examples.md) · [Project overview](../README.md)

## [Stereo audio](examples/audio.md)

Play effects, stream music and mix procedural audio with a device or an offline buffer.

## Core

### [Memory and byte order](examples/memory.md)

Read a binary record from a mapped file or a buffer. Check the payload size, take a slice and choose how to keep the bytes alive.

### [Concurrency](examples/parallel.md)

Choose how to distribute work and when to wait for results. Follow a PNG encoder from independent compression tasks to ordered writes.

[Thread pool](examples/parallel.md#one-pool-many-submissions) · [Queues](examples/parallel.md#submit-independent-jobs) · [Parallel loops](examples/parallel.md#divide-a-range) · [Task graphs](examples/parallel.md#connect-stages)

### [Compression](examples/compression.md)

Choose what a reader can decode independently, how much output to buffer and when to reuse compression history.

[One-shot compression](examples/compression.md#compress-one-object) · [Callbacks and cancellation](examples/compression.md#deliver-output-in-chunks) · [Stateful streams](examples/compression.md#keep-history-between-messages)

## [Filesystem](examples/filesystem.md)

Read a file from disk, a nested archive or an in-memory container through the same interface.

[Container lookup](examples/filesystem.md#how-container-access-works) · [Reusing a Path](examples/filesystem.md#optimized-container-access-with-path) · [HBS and compression levels](examples/filesystem.md#compression-levels)

## [Images](examples/image.md)

Inspect an image header, choose where pixels live and receive updates as regions finish decoding.

[Pixel formats](examples/image.md#image-format-system) · [Decoding](examples/image.md#low-level-decoding) · [Async callbacks](examples/image.md#asynchronous-decoding) · [ICC profiles](examples/image.md#color-management-and-icc-profiles)

## [Vulkan textures](examples/texture_decoder.md)

Follow a file from `TextureDecoder::decode()` to a sampled Vulkan image. See when the GPU keeps compressed blocks, runs a compute shader or receives pixels from the CPU.

[Block formats and Basis](examples/texture_decoder.md#compressed-textures) · [JPEG compute](examples/texture_decoder.md#jpeg-compute) · [Color and ICC](examples/texture_decoder.md#color-and-icc) · [Mipmaps](examples/texture_decoder.md#mipmaps)
