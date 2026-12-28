# Concurrency in Mango

[Documentation](../README.md) · [Examples](examples.md) · [Compression](compression.md) · [Image decoding](image.md#asynchronous-decoding)

![A programmer juggling glowing balls in front of a SIMD display](../simd.jpg)

*Multitasking.*

Suppose you have 100 strips of an image to compress. The strips can finish in
any order, but the file needs them in sequence. Which part needs a thread?
Which part just needs to know when another task has finished?

Start with the ordering your data requires. The [PNG encoder](#in-the-png-encoder)
at the end of this guide puts the pieces together.

| What has to happen? | Use | Where it runs |
| --- | --- | --- |
| Process independent parts of one interval and wait | [parallel_for](#divide-a-range) | Shared pool and caller |
| Submit independent jobs as you discover them | [ConcurrentQueue](#submit-independent-jobs) | Shared pool and cooperative waiters |
| Run operations one at a time in submission order | [SerialQueue](#serialize-submissions) | One dedicated thread per queue |
| Reserve output order before the results exist | [TicketQueue](#reserve-output-order) | One dedicated consumer per queue |
| Release each stage when its inputs are ready | [TaskGraph](#connect-stages) | Shared pool and cooperative waiters |

The examples below are self-contained C++20 functions. Include the headers shown
and link to Mango. You can use the queue APIs without including either of the
two higher-level headers.

## One pool, many submissions

```mermaid
flowchart TB
    A["ConcurrentQueue"] --> Q
    B["parallel_for runners"] --> Q
    C["Ready graph tasks"] --> Q
    Q[("ThreadPool ready queue")] --> W1["Worker 1"]
    Q --> W2["Worker 2"]
    Q --> W3["Worker N"]
    Q -.-> H["Caller helping in wait()"]
    S["SerialQueue"] --> D["Dedicated FIFO thread"]
    T["TicketQueue"] --> E["Dedicated ticket consumer"]
```

By default, the first three APIs submit to `ThreadPool::getInstance()`.
Creating ten concurrent queues gives you ten ways to track completion on
that pool. The worker count stays fixed. An explicit `ThreadPool pool(4)`
creates **another four workers**. Pass that same object to
`ConcurrentQueue queue(pool)`, `parallel_for(pool, ...)` and `graph.run(pool)`
to give those operations a common budget.

A cooperative wait checks its own outstanding work but can execute **any**
ready task in the same pool. If the queue is empty and work is still running,
the waiter briefly spins, yields and then parks. A new submission or a queue
draining to zero wakes waiters. With zero workers, a cooperative caller can
still drive execution. With several outside callers, the number of threads
doing work can exceed the worker count.

This has a practical consequence. Release locks before calling `wait()`.
The next task your thread picks up could need the very lock you are holding.

## Submit independent jobs

A decoder walking a JPEG stream discovers restart markers in sequence. As
soon as it knows the bounds of one band, it can hand off that band and keep
scanning. The same pattern works for the independent columns below.

```cpp
#include <mango/core/thread.hpp>
#include <array>

std::array<int, 3> column_sums(const std::array<int, 6>& pixels)
{
    std::array<int, 3> sums {};
    mango::ConcurrentQueue jobs;
    for (int x = 0; x < 3; ++x)
    {
        jobs.enqueue([&, x] { sums[x] = pixels[x] + pixels[x + 3]; });
    }
    jobs.wait();
    return sums;
}
```

Each job copies its column number and writes a distinct element. The explicit
wait makes it safe to read or return the array. A queue also waits during
destruction, but a return expression can read the array *before* local
destructors run. If you already have a batch of callables, `enqueue_bulk()`
publishes them together. For tiny jobs, group several iterations per callable.

`ConcurrentQueue::cancel()` marks the queue cancelled, drains it and resets
the flag. Pending tasks can be skipped. Running tasks can check
`isCancelled()` at suitable boundaries. Request cancellation from outside
the queue so a task never ends up waiting for itself.

### Keep data alive across jobs

A helper can return while its work is still queued if the caller owns the
queue. Capture a copy of the allocation owner in each job. Here each job
fills a different row of the same buffer.

```cpp
#include <mango/core/memory.hpp>
#include <mango/core/thread.hpp>
#include <algorithm>

mango::SharedMemory makeGradient(mango::ConcurrentQueue& jobs)
{
    mango::SharedMemory pixels(256 * 256);
    for (int y = 0; y < 256; ++y)
    {
        jobs.enqueue([pixels, y]
        {
            mango::Memory image = pixels;
            std::fill_n(image.address + y * 256, 256, mango::u8(y));
        });
    }
    return pixels;
}
```

Call `jobs.wait()` before reading the completed image. Copying
`SharedMemory` keeps the bytes alive even if the caller discards the result
early. It does nothing to order reads and writes. Capturing a
[plain memory view](memory.md#who-owns-the-bytes) would copy only the
address and size.

## Divide a range

Here a flat grayscale image has one byte per pixel and no row padding. The
caller supplies `width * height` bytes. Each invocation gets a half-open
interval of whole rows.

```cpp
#include <mango/core/parallel.hpp>
#include <vector>

void invert(std::vector<unsigned char>& pixels, int width, int height)
{
    mango::parallel_for(0, height, [&](int first, int last)
    {
        for (int y = first; y < last; ++y)
        {
            auto row = pixels.data() + size_t(y) * width;
            for (int x = 0; x < width; ++x)
                row[x] = 255 - row[x];
        }
    }, 16);
}
```

For 100 rows and a minimum grain of 16, Mango can make six balanced chunks.
On a two-worker pool, one possible schedule looks like this. The worker
processing the expensive second chunk finishes later, so another runner
takes more work.

```mermaid
flowchart LR
    W1["Worker 1"] --> A["0–16"] --> D["51–67"] --> F["84–99"]
    W2["Worker 2"] --> B["17–33 · expensive"]
    H["Waiting caller"] --> C["34–50"] --> E["68–83"]
    F --> R["Return"]
    B --> R
    E --> R
```

SIMD and task parallelism work together here. A worker can take a chunk of
rows from the pool and use vector instructions to invert several pixels at
a time within each row.

The diagram uses inclusive row numbers. The first call receives `(0, 17)`.
A few runners share a counter and claim the next chunk when they finish.
The current implementation caps chunks at 16 per worker and runners at
the worker count plus one. Treat those numbers as tuning choices. The API
guarantees no particular assignment or completion order.

- Grain defaults to one. Increase it when each iteration does little work.
  Keep enough chunks to spread uneven costs across cores.
- Empty and reversed intervals do nothing. One chunk, a zero-worker pool
  or a call inside a pool task results in one local invocation.
- The callable can run concurrently. Keep scratch storage inside the callback
  or partition it by range. The call waits before returning and propagates
  the first captured exception. Other chunks may already have run.

**Nested work.** A `ConcurrentQueue` constructed inside a pool task collects
local work. Its `wait()` drains that work on the current thread. Likewise a
nested synchronous `parallel_for` calls the function once for the full range.
Use a [graph range](#connect-stages) to expose a second level of parallelism
without keeping a parent task occupied.

## Serialize submissions

`SerialQueue` is useful when one thread should own a sequence of operations.
Here the caller can continue preparing commands while the queue processes
earlier ones.

```cpp
#include <mango/core/thread.hpp>
#include <string>

std::string log_commands()
{
    std::string log;
    mango::SerialQueue writer;
    writer.enqueue([&] { log += "open "; });
    writer.enqueue([&] { log += "write "; });
    writer.enqueue([&] { log += "close"; });
    writer.wait();
    return log;
}
```

The dedicated thread takes one operation at a time from the front of the
queue. The caller sleeps during `wait()`. If several workers enqueue their
results here, the writer observes the order those results arrived.

## Reserve output order

To preserve the original strip order even when strip 2 finishes first,
acquire tickets before starting the producers. Each producer publishes one
small function that the ticket consumer will run later.

```cpp
#include <mango/core/thread.hpp>
#include <array>

std::array<int, 3> ordered_squares()
{
    std::array<int, 3> output {};
    int cursor = 0;
    mango::TicketQueue writer;
    mango::ConcurrentQueue producers;
    for (int i = 0; i < 3; ++i)
    {
        auto ticket = writer.acquire();
        producers.enqueue([&, i, ticket]
        {
            int value = i * i;
            ticket.consume([&, value] { output[cursor++] = value; });
        });
    }
    producers.wait();
    writer.wait();
    return output;
}
```

```mermaid
sequenceDiagram
    participant P as Producer tasks
    participant Q as Ticket queue
    participant W as Consumer thread
    P->>Q: Publish ticket 2
    P->>Q: Publish ticket 0
    Q->>W: Run ticket 0
    Note over Q,W: Ticket 2 is ready, but 1 is missing
    P->>Q: Publish ticket 1
    Q->>W: Run ticket 1
    Q->>W: Run ticket 2
```

Only the consumer updates `cursor`. Capture the result by value because the
producer may be gone by the time the consumer runs. Publish each ticket once.
If all copies of an unused ticket are destroyed, its slot becomes a no-op.
Keeping an unpublished ticket alive while waiting for the writer stalls the
queue. A slow early ticket also lets later results accumulate in memory.

## Connect stages

A graph makes dependency edges explicit. Below, filling the array needs its
storage. Once **all** the fill chunks finish, the maximum and sum can run
independently. A final task reads both results.

```mermaid
flowchart LR
    P["Resize"] --> F1["Fill range A"]
    P --> F2["Fill range B"]
    P --> F3["Fill range …"]
    F1 --> J(("Join"))
    F2 --> J
    F3 --> J
    J --> M["Maximum"]
    J --> S["Sum"]
    M --> D["Compute score"]
    S --> D
```

```cpp
#include <mango/core/taskgraph.hpp>
#include <algorithm>
#include <numeric>
#include <vector>

long long score()
{
    std::vector<int> values;
    int peak = 0;
    long long sum = 0;
    long long result = 0;
    mango::TaskGraph graph;

    auto prepare = graph.add([&] { values.resize(4096); });
    auto fill = graph.parallel_for(0, 4096, [&](int first, int last)
    {
        for (int i = first; i < last; ++i)
            values[i] = i * i;
    }, 64);
    auto maximum = graph.add([&]
    {
        peak = *std::max_element(values.begin(), values.end());
    });
    auto total = graph.add([&]
    {
        sum = std::accumulate(values.begin(), values.end(), 0LL);
    });
    auto finish = graph.add([&] { result = sum + peak; });

    prepare.precede(fill);
    fill.precede(maximum, total);
    maximum.precede(finish);
    total.precede(finish);

    auto execution = graph.submit();
    execution.wait();
    return result;
}
```

### How a node becomes ready

1. **Compile.** The first `submit()` or `run()` checks for cycles, finds roots
   and assigns counter slots to joins and parallel ranges. This freezes the
   graph. Build on one thread and call `compile()` explicitly before sharing.
2. **Submit.** A run owns fresh counters. Only roots are ready initially.
   At a fork the worker can keep one successor and publish the others.
   Single-input chains can continue inline. Long chains periodically yield
   back to the pool.
3. **Join.** The last fill chunk releases the next stage. The final score
   starts with two prerequisites. The first arrival changes its counter from
   two to one. The second takes it to zero and can read both published results.
   No worker has to sit at the join waiting for the other branch.
4. **Drain.** Use `graph.run()` for a synchronous call. With `submit()`, keep the
   returned handle to overlap work and call `wait()` to observe errors.
   Destroying the handle waits and discards unobserved errors.

The handle keeps the compiled plan alive. The caller owns the pool and any
referenced data. Keep both alive through completion. Runs share the stored
callbacks, so the example can be replayed sequentially but overlapping runs
would race on its captured variables.

**Failures.** A graph catches a task exception, cancels pending work and
rethrows the first failure at `run()` or `wait()`. Tasks already executing can
finish. For plain queue jobs, catch exceptions inside the job and report
failure to the caller yourself. An exception escaping a worker can terminate
the process.

## In the PNG encoder

Mango's [PNG writer](../../source/mango/image/image_png.cpp) builds two tasks
per segment. Compression tasks can run in any order. Only the chain of IDAT
writes touches the output stream during this stage.

```mermaid
flowchart TB
    A["Filter, compress, CRC 0"] --> X["Write IDAT 0"]
    B["Filter, compress, CRC 1"] --> Y["Write IDAT 1"]
    C["Filter, compress, CRC 2"] --> Z["Write IDAT 2"]
    X --> Y --> Z
```

If segment 1 finishes compression before segment 0, its write still has
one dependency. Once IDAT 0 is written, IDAT 1 can follow immediately, even
while segment 2 is compressing. The write chain combines the Adler checksums
in file order. The last writer patches the four final checksum bytes and
finishes that chunk's CRC. No extra writer thread is required.

Compare this with [compression callbacks](compression.md#deliver-output-in-chunks),
where the codec determines when it has bytes to deliver.

**Source tour** · [Queues and pool](../../source/mango/core/thread.cpp) ·
[Range partitioning](../../include/mango/core/parallel.hpp) ·
[Graph execution](../../source/mango/core/taskgraph.cpp) ·
[Concurrency tests](../../tests/core_parallel.cpp)
