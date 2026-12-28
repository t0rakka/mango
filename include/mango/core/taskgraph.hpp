/*
    MANGO Multimedia Development Platform
    Copyright (C) 2012-2026 Twilight Finland 3D Oy Ltd. All rights reserved.
*/
#pragma once

#include <mango/core/parallel.hpp>

namespace mango
{
    // Build on one thread. compile() freezes the graph and checks for cycles.
    // Once compiled, submissions may overlap if captured data and callbacks
    // support it. The pool and referenced data must outlive the execution.
    class TaskGraph : private NonCopyable
    {
        struct Plan;
        struct State;
        std::shared_ptr<Plan> m_plan;

    public:
        class Task
        {
            friend class TaskGraph;
            TaskGraph* m_graph;
            size_t m_index;

            Task(TaskGraph* graph, size_t index)
                : m_graph(graph), m_index(index)
            {
            }

        public:
            // Handles are valid during construction while the graph is alive.
            void precede(Task next) const;

            template <class... Rest>
            void precede(Task next, Task second, Rest... rest) const
            {
                precede(next);
                precede(second, rest...);
            }
        };

        class Execution
        {
            friend class TaskGraph;
            std::unique_ptr<State> m_state;
            explicit Execution(std::unique_ptr<State> state);

        public:
            Execution(Execution&&) noexcept;
            Execution& operator = (Execution&&) noexcept;
            ~Execution();

            // Cooperative wait. Explicit wait rethrows the first task failure.
            // Destruction drains outstanding work without reporting errors.
            void wait();
        };

        TaskGraph();
        Task add(std::function<void()> function);

        // A fork/join stage. Only its last chunk releases the successors.
        template <std::integral I, class F>
        Task parallel_for(I begin, I end, F&& function, size_t grain = 1)
        {
            const detail::ParallelRange<I> range(begin, end);
            return addStage(range.limit(grain),
                [range, fn = std::forward<F>(function)](size_t i, size_t count) mutable
                {
                    if (range.length)
                        fn(range.boundary(i, count), range.boundary(i + 1, count));
                });
        }

        void compile();
        [[nodiscard]] Execution submit(ThreadPool& pool = ThreadPool::getInstance());
        void run(ThreadPool& pool = ThreadPool::getInstance());

    private:
        Task addStage(size_t limit, std::function<void(size_t, size_t)> function);
    };
}
