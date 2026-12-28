# Parallel work on Mango's thread pool

Both APIs use `mango::ThreadPool::getInstance()` by default. They can share an
explicit pool with `ConcurrentQueue`. Neither creates any additional workers.
A thread waiting for completion can help execute other ready work in the pool.

## Independent ranges

Include `<mango/core/parallel.hpp>` for synchronous loops. The callback receives
a half-open interval. Here each call processes at least 16 rows unless the
whole image is smaller.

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

The optional minimum grain defaults to one. Choose a larger grain when each
iteration is cheap. Workers claim more chunks as they finish. Empty or reversed
intervals do no work. Inside a pool task the synchronous loop runs locally,
following the existing nested queue policy. Pass a pool as the first argument
to use `parallel_for(pool, first, last, callback, grain)`.

## Reusable dependencies

Include `<mango/core/taskgraph.hpp>` for a graph. A graph range can distribute
work across the pool even when launched by a predecessor. The last chunk
releases the successors. No worker waits for the other chunks.

```cpp
#include <mango/core/taskgraph.hpp>
#include <algorithm>
#include <numeric>
#include <vector>

void process(std::vector<int>& values, int& peak, long long& sum)
{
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

    prepare.precede(fill);
    fill.precede(maximum, total);

    auto execution = graph.submit();
    execution.wait();
}
```

- Build on one thread. The first `submit()` or `run()` compiles the graph,
  checks for cycles and freezes the topology. Call `compile()` explicitly
  before sharing the graph across threads.
- Use `graph.run(pool)` for synchronous execution or `graph.submit(pool)` for
  an execution handle. A handle keeps the compiled graph alive. Keep the pool
  and data referenced by callbacks alive until the handle drains.
- Each submission has its own dependency counters. The callbacks and captures
  are shared. Overlap runs only if those callbacks and data are safe to share.
- Express dependencies with edges. Avoid blocking on another task or holding
  locks across a cooperative wait. Execution order among ready tasks is unspecified.
- A throwing graph task cancels pending work. Already running tasks can finish.
  Call `wait()` or `run()` to observe the first exception. Destroying a handle
  waits for completion and discards unobserved errors.
