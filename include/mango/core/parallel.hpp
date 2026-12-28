/*
    MANGO Multimedia Development Platform
    Copyright (C) 2012-2026 Twilight Finland 3D Oy Ltd. All rights reserved.
*/
#pragma once

#include <algorithm>
#include <concepts>
#include <utility>
#include <mango/core/thread.hpp>

namespace mango
{
    namespace detail
    {
        // Balance the remainder across the first ranges. Unsigned subtraction
        // also handles intervals spanning the entire signed index domain.
        template <std::integral I>
        struct ParallelRange
        {
            I first;
            size_t length;

            ParallelRange(I begin, I end)
                : first(begin)
                , length(begin < end ? size_t(end) - size_t(begin) : 0)
            {
                static_assert(sizeof(I) <= sizeof(size_t));
            }

            size_t limit(size_t grain) const
            {
                return std::max<size_t>(1, length / std::max<size_t>(1, grain));
            }

            I boundary(size_t i, size_t count) const
            {
                return I(size_t(first) + i * (length / count) + std::min(i, length % count));
            }
        };
    }

    // Synchronous half-open ranges. The shared callable must support concurrent
    // calls. A nested call follows ConcurrentQueue's local execution policy.
    template <std::integral I, class F>
    void parallel_for(ThreadPool& pool, I begin, I end, F&& function, size_t grain = 1)
    {
        const detail::ParallelRange<I> range(begin, end);
        if (!range.length)
            return;

        const size_t workers = size_t(pool.size());
        const size_t count = std::min(range.limit(grain), workers * 16);
        if (count <= 1)
        {
            function(begin, end);
            return;
        }

        std::exception_ptr error;
        std::atomic_flag failed {};
        // Submit one runner per participant. Claiming additional chunks
        // locally keeps fast cores busy without publishing every chunk.
        std::atomic<size_t> next { 0 };
        auto run = [&]
        {
            try
            {
                for (;;)
                {
                    const size_t i = next.fetch_add(1, std::memory_order_relaxed);
                    if (i >= count)
                        break;
                    function(range.boundary(i, count), range.boundary(i + 1, count));
                }
            }
            catch (...)
            {
                if (!failed.test_and_set())
                    error = std::current_exception();
            }
        };

        ConcurrentQueue queue(pool);
        if (queue.isNested())
        {
            function(begin, end);
            return;
        }

        std::vector<std::function<void()>> tasks(std::min(count, workers + 1), std::ref(run));

        queue.enqueue_bulk(std::move(tasks));
        queue.wait();
        if (error)
            std::rethrow_exception(error);
    }

    template <std::integral I, class F>
    void parallel_for(I begin, I end, F&& function, size_t grain = 1)
    {
        parallel_for(ThreadPool::getInstance(), begin, end, std::forward<F>(function), grain);
    }
}
