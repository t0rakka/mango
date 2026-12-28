/*
    MANGO Multimedia Development Platform
    Copyright (C) 2012-2026 Twilight Finland 3D Oy Ltd. All rights reserved.
*/
#include <mango/core/taskgraph.hpp>

namespace mango
{
    struct TaskGraph::Plan
    {
        struct Node
        {
            std::function<void(size_t, size_t)> function;
            size_t limit;
            size_t inputs = 0;
            size_t slot = 0;
            std::vector<size_t> successors;
        };

        std::vector<Node> nodes;
        std::vector<size_t> roots;
        std::vector<size_t> counters;
        bool compiled = false;
    };

    TaskGraph::TaskGraph()
        : m_plan(std::make_shared<Plan>())
    {
    }

    TaskGraph::Task TaskGraph::add(std::function<void()> function)
    {
        return addStage(1, [fn = std::move(function)](size_t, size_t) { fn(); });
    }

    TaskGraph::Task TaskGraph::addStage(size_t limit, std::function<void(size_t, size_t)> function)
    {
        if (m_plan->compiled)
            MANGO_EXCEPTION("[TaskGraph] Cannot modify a compiled graph.");

        const size_t index = m_plan->nodes.size();
        m_plan->nodes.push_back({ std::move(function), limit, 0, 0, {} });
        return Task(this, index);
    }

    void TaskGraph::Task::precede(Task next) const
    {
        if (m_graph != next.m_graph)
            MANGO_EXCEPTION("[TaskGraph] Both tasks must belong to the same graph.");

        Plan& plan = *m_graph->m_plan;
        if (plan.compiled)
            MANGO_EXCEPTION("[TaskGraph] Cannot modify a compiled graph.");

        plan.nodes[m_index].successors.push_back(next.m_index);
        ++plan.nodes[next.m_index].inputs;
    }

    void TaskGraph::compile()
    {
        Plan& plan = *m_plan;
        if (plan.compiled)
            return;

        std::vector<size_t> pending(plan.nodes.size());
        std::vector<size_t> order;
        order.reserve(plan.nodes.size());
        for (size_t i = 0; i < plan.nodes.size(); ++i)
        {
            pending[i] = plan.nodes[i].inputs;
            if (!pending[i])
                order.push_back(i);
        }

        const size_t roots = order.size();
        for (size_t i = 0; i < order.size(); ++i)
        {
            for (size_t next : plan.nodes[order[i]].successors)
            {
                if (--pending[next] == 0)
                    order.push_back(next);
            }
        }
        if (order.size() != plan.nodes.size())
            MANGO_EXCEPTION("[TaskGraph] Dependency cycle.");

        plan.roots.assign(order.begin(), order.begin() + roots);
        // Independent tasks and single-input chains need no per-run storage.
        plan.counters.clear();
        for (auto& node : plan.nodes)
        {
            if (node.inputs > 1 || node.limit > 1)
            {
                node.slot = plan.counters.size();
                plan.counters.push_back(node.inputs);
            }
        }
        plan.compiled = true;
    }

    struct TaskGraph::State
    {
        ThreadPool& pool;
        ThreadPool::Queue queue;
        std::shared_ptr<const Plan> plan;
        std::unique_ptr<std::atomic<size_t>[]> pending;
        const size_t budget;
        std::exception_ptr error;

        State(ThreadPool& executor, std::shared_ptr<const Plan> compiled)
            : pool(executor)
            , queue(&executor, "")
            , plan(std::move(compiled))
            , budget(std::max<size_t>(1, size_t(pool.size()) * 4))
        {
            const size_t count = plan->counters.size();
            if (count)
            {
                pending = std::make_unique<std::atomic<size_t>[]>(count);
                for (size_t i = 0; i < count; ++i)
                    pending[i].store(plan->counters[i], std::memory_order_relaxed);
            }
        }

        void publish(const std::vector<size_t>& indices)
        {
            if (indices.size() == 1)
            {
                pool.enqueue(&queue, [this, i = indices.front()] { execute(i); });
            }
            else if (!indices.empty())
            {
                std::vector<std::function<void()>> tasks;
                tasks.reserve(indices.size());
                for (size_t i : indices)
                    tasks.emplace_back([this, i] { execute(i); });
                pool.enqueue_bulk(&queue, std::move(tasks));
            }
        }

        // Every continuation is published before its parent returns. Thus the
        // pool's outstanding count covers the whole run, including forks.
        void execute(size_t index, size_t chunk = 0)
        {
            try
            {
                const size_t end = plan->nodes.size();
                for (int depth = 0; depth < 64; ++depth)
                {
                    if (queue.cancelled.load(std::memory_order_relaxed))
                        return;

                    const Plan::Node& node = plan->nodes[index];
                    const size_t count = std::min(node.limit, budget);
                    if (count > 1 && chunk == 0)
                    {
                        // The input join has completed. Reuse its counter for
                        // the range join and keep the first chunk on this worker.
                        pending[node.slot].store(count, std::memory_order_relaxed);
                        std::vector<std::function<void()>> tasks;
                        tasks.reserve(count - 1);
                        for (size_t i = 1; i < count; ++i)
                            tasks.emplace_back([this, index, i] { execute(index, i); });
                        pool.enqueue_bulk(&queue, std::move(tasks));
                    }

                    node.function(chunk, count);
                    if (count > 1 && pending[node.slot].fetch_sub(1, std::memory_order_acq_rel) != 1)
                        return;

                    // The last arrival acquires the writes from all predecessors.
                    // Single-input chains need neither an atomic nor a queue hop.
                    size_t first = end;
                    std::vector<size_t> others;
                    for (size_t next : node.successors)
                    {
                        const Plan::Node& successor = plan->nodes[next];
                        if (successor.inputs > 1 &&
                            pending[successor.slot].fetch_sub(1, std::memory_order_acq_rel) != 1)
                            continue;

                        if (first == end)
                            first = next;
                        else if (node.successors.size() == 2)
                            pool.enqueue(&queue, [this, next] { execute(next); });
                        else
                            others.push_back(next);
                    }
                    if (first == end)
                        return;

                    publish(others);
                    index = first;
                    chunk = 0;
                }

                // Yield long chains to unrelated pool work.
                pool.enqueue(&queue, [this, index] { execute(index); });
            }
            catch (...)
            {
                if (!queue.cancelled.exchange(true))
                    error = std::current_exception();
            }
        }
    };

    TaskGraph::Execution::Execution(std::unique_ptr<State> state)
        : m_state(std::move(state))
    {
    }

    TaskGraph::Execution::Execution(Execution&&) noexcept = default;

    TaskGraph::Execution& TaskGraph::Execution::operator = (Execution&& other) noexcept
    {
        Execution previous(std::move(other));
        m_state.swap(previous.m_state);
        return *this;
    }

    TaskGraph::Execution::~Execution()
    {
        if (m_state)
            m_state->pool.wait(&m_state->queue);
    }

    void TaskGraph::Execution::wait()
    {
        if (m_state)
        {
            m_state->pool.wait(&m_state->queue);
            if (m_state->error)
                std::rethrow_exception(m_state->error);
        }
    }

    TaskGraph::Execution TaskGraph::submit(ThreadPool& pool)
    {
        compile();
        Execution execution(std::make_unique<State>(pool, m_plan));
        execution.m_state->publish(m_plan->roots);
        return execution;
    }

    void TaskGraph::run(ThreadPool& pool)
    {
        submit(pool).wait();
    }
}
