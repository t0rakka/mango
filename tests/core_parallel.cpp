/*
    MANGO Multimedia Development Platform
    Copyright (C) 2012-2026 Twilight Finland 3D Oy Ltd. All rights reserved.
*/
#include "core_test.hpp"
#include <mango/core/taskgraph.hpp>
#include <limits>

using namespace mango;

namespace
{
    bool ranges()
    {
        ThreadPool pool(3);
        std::atomic<int> hits[101] {};
        std::atomic<int> calls { 0 };
        auto visit = [&](int a, int b)
        {
            ++calls;
            for (int i = a; i < b; ++i)
                ++hits[i + 50];
        };
        parallel_for(pool, 5, 5, visit);
        parallel_for(pool, 5, 2, visit);
        CORE_CHECK(calls == 0);
        parallel_for(pool, -50, 51, visit, 17);
        CORE_CHECK(calls > 1 && calls <= 5);
        for (auto& hit : hits)
            CORE_CHECK(hit == 1);

        std::atomic<size_t> total { 0 };
        parallel_for(pool, std::numeric_limits<int>::min(), std::numeric_limits<int>::max(),
            [&](int a, int b) { total += size_t(b) - size_t(a); });
        CORE_CHECK(total == std::numeric_limits<unsigned>::max());
        return true;
    }

    bool joins()
    {
        for (int size : { 0, 1, 4 })
        {
            ThreadPool pool(size);
            TaskGraph graph;
            graph.run(pool);
            int a = 0, b = 0, result = 0;
            int values[257] {};
            TaskGraph pipeline;
            auto left = pipeline.add([&] { a = 3; });
            auto right = pipeline.add([&] { b = 7; });
            auto rows = pipeline.parallel_for(0, 257, [&](int first, int last)
            {
                for (int i = first; i < last; ++i)
                    values[i] = a + b;
            });
            auto empty = pipeline.parallel_for(3, 3, [](int, int) { throw 1; });
            auto finish = pipeline.add([&]
            {
                for (int value : values)
                    result += value;
            });
            left.precede(rows);
            right.precede(rows);
            rows.precede(empty);
            empty.precede(finish);
            pipeline.compile();
            for (int i = 0; i < 50; ++i)
            {
                a = b = result = 0;
                std::fill_n(values, 257, 0);
                pipeline.run(pool);
                CORE_CHECK(result == 2570);
            }
        }
        return true;
    }

    bool mixed()
    {
        ThreadPool pool(3);
        std::atomic<int> total { 0 };
        TaskGraph graph;
        auto start = graph.add([&] { ++total; });
        auto finish = graph.add([&] { ++total; });
        for (int i = 0; i < 32; ++i)
        {
            auto task = graph.add([&] { ++total; });
            start.precede(task);
            task.precede(finish);
        }
        graph.compile();

        ConcurrentQueue queue(pool);
        for (int i = 0; i < 64; ++i)
            queue.enqueue([&] { ++total; });
        {
            auto a = graph.submit(pool);
            auto b = graph.submit(pool);
            b.wait();
            b.wait();
        }
        queue.wait();
        CORE_CHECK(total == 64 + 2 * 34);

        // Submit from a worker, with only the caller available for progress.
        ThreadPool local(0);
        ConcurrentQueue parent(local);
        parent.enqueue([&] { graph.run(local); });
        parent.wait();
        CORE_CHECK(total == 64 + 3 * 34);
        return true;
    }

    bool lifetime()
    {
        ThreadPool pool(0);
        int value = 0;
        auto submit = [&]
        {
            TaskGraph graph;
            auto step = [&] { ++value; };
            auto previous = graph.add(step);
            for (int i = 1; i < 4096; ++i)
            {
                auto next = graph.add(step);
                previous.precede(next);
                previous = next;
            }
            return graph.submit(pool);
        };
        {
            auto execution = submit();
            CORE_CHECK(value == 0);
        }
        CORE_CHECK(value == 4096);
        return true;
    }

    bool validation()
    {
        TaskGraph graph, other;
        auto a = graph.add([] {});
        auto b = graph.add([] {});
        auto c = other.add([] {});
        try { a.precede(c); return false; }
        catch (const Exception&) {}
        a.precede(b);
        b.precede(a);
        try { graph.compile(); return false; }
        catch (const Exception&) {}
        other.compile();
        try { other.add([] {}); return false; }
        catch (const Exception&) {}
        return true;
    }

    bool failures()
    {
        ThreadPool pool(3);
        TaskGraph graph;
        bool ran = false;
        auto range = graph.parallel_for(0, 100, [](int a, int) { if (!a) throw 42; });
        range.precede(graph.add([&] { ran = true; }));
        try { graph.run(pool); return false; }
        catch (int e) { CORE_CHECK(e == 42); }
        CORE_CHECK(!ran);
        try { parallel_for(pool, 0, 100, [](int, int) { throw 99; }); return false; }
        catch (int e) { CORE_CHECK(e == 99); }
        return true;
    }
}

int main(int argc, char* argv[])
{
    const test::Case cases[] =
    {
        { "ranges", ranges },
        { "joins", joins },
        { "mixed", mixed },
        { "lifetime", lifetime },
        { "validation", validation },
        { "failures", failures },
    };
    return test::run_cases("core_parallel", cases, std::size(cases), argc, argv);
}
