# Memory and byte order

[Documentation](../README.md) · [Examples](examples.md) · [Filesystem](filesystem.md) · [Concurrency](parallel.md#keep-data-alive-across-jobs)

Suppose an asset pack holds a series of records. Each record starts with an eight-byte little-endian header followed by a variable number of bytes. The same parser can read a record from a mapped file, a decompressed ZIP entry or a network buffer.

| Offset | Stored type | Meaning |
| --- | --- | --- |
| 0 | 16-bit unsigned | Record type |
| 2 | 16-bit unsigned | Version |
| 4 | 32-bit unsigned | Payload length in bytes |
| 8 | Bytes | Payload |

## Read a record

`ConstMemory` carries a read-only address and a byte count. Check that the header fits before constructing a cursor. Each read advances the cursor by the width of the field, even when the starting address is unaligned.

```cpp
#include <mango/core/memory.hpp>
#include <mango/core/pointer.hpp>
#include <optional>

using namespace mango;

struct Record
{
    u16 type;
    u16 version;
    ConstMemory payload;
};

std::optional<Record> readRecord(ConstMemory bytes)
{
    if (bytes.size < 8)
        return std::nullopt;

    LittleEndianConstPointer p = bytes.address;
    u16 type = p.read16();
    u16 version = p.read16();
    u32 length = p.read32();
    if (length > bytes.size - 8)
        return std::nullopt;

    return Record { type, version, ConstMemory(bytes.address + 8, length) };
}
```

The cursor knows the byte order. It has no end pointer. Checking the length against the remaining bytes also avoids adding an untrusted length to the offset.

The payload borrows storage from the input. For example, keep `pack` alive while using the record.

```cpp
#include <mango/filesystem/filesystem.hpp>
#include <iostream>

void inspectPack()
{
    filesystem::File pack("assets.zip/records.bin");
    if (auto record = readRecord(pack))
        std::cout << record->type << " holds " << record->payload.size << " bytes\n";
}
```

## Write into a slice

`Memory` is the writable counterpart. Here the record starts one byte into an array, so the first field can be unaligned. The cursor writes directly into the original array.

```cpp
#include <array>

std::array<u8, 12> makePack()
{
    std::array<u8, 12> data {};
    Memory buffer(data.data(), data.size());
    Memory header = buffer.slice(1, 8);
    LittleEndianPointer p = header.address;
    p.write16(7);
    p.write16(1);
    p.write32(3);
    data[9] = 'c';
    data[10] = 'a';
    data[11] = 't';
    return data;
}
```

Skip the first byte to read back the record. The result has type 7, version 1 and the three bytes `cat`.

```cpp
auto data = makePack();
ConstMemory pack(data.data(), data.size());
auto record = readRecord(pack.slice(1));
```

**Slice lengths have a special case.** `slice(offset)` and `slice(offset, 0)` both return the remaining bytes. A positive length is clamped to the available range. The parser constructs its payload explicitly so an empty record stays empty even when another record follows.

## Choose a reader

For a single field at a known offset, use `littleEndian::uload32(bytes.address + 4)` after checking the header size. For sequential fields use a cursor. When the input already implements `Stream`, wrap it in a byte-order adapter.

```cpp
#include <mango/core/stream.hpp>

u32 readPayloadLength(Stream& input)
{
    LittleEndianStream stream = input;
    stream.seek(4, Stream::SeekMode::Current);
    return stream.read32();
}
```

This assumes a seekable stream positioned at a complete record. It leaves the stream at the first payload byte. For big-endian records use `bigEndian::uload32`, `BigEndianConstPointer` or `BigEndianStream`. Mango selects the native or byte-swapping implementation at compile time.

## Who owns the bytes?

| Type | Lifetime |
| --- | --- |
| `Memory` and `ConstMemory` | Copies and slices borrow the original allocation. Resizing a vector can invalidate all its views. |
| `SharedMemory` | Copies share an allocation. [Capture the owner by value](parallel.md#keep-data-alive-across-jobs) when a queued task needs it. |
| `VirtualMemory` | A backend supplies the view and manages cleanup. A mapped file may need unmapping, while a compressed archive entry may own a decompressed buffer. |

A conversion to a plain view always leaves lifetime management with the owner. See [how containers supply file bytes](filesystem.md#how-container-access-works).
