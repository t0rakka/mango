/*
    MANGO Multimedia Development Platform
    Copyright (C) 2012-2026 Twilight Finland 3D Oy Ltd. All rights reserved.
*/
#pragma once

#include <queue>
#include <vector>
#include <memory>
#include <string>
#include <thread>
#include <mutex>
#include <functional>
#include <condition_variable>
#include <mango/core/exception.hpp>
#include <mango/core/memory.hpp>
#include <mango/core/atomic.hpp>

namespace mango
{

    // ----------------------------------------------------------------------------------
    // ThreadPool
    // ----------------------------------------------------------------------------------

    /*
        Bounded thread pool shared by all ConcurrentQueue instances. Worker count is
        fixed; each running task occupies one slot until it returns.

        Submit only ready work. TaskGraph releases successors as their prerequisites
        finish so workers never have to block on dependency edges.
    */

    class ThreadPool : private NonCopyable
    {
    private:
        friend class ConcurrentQueue;
        friend class TaskGraph;

        struct Queue
        {
            ThreadPool* pool;
            std::string name;

            alignas(64) std::atomic<size_t> task_counter { 0 };
            alignas(64) std::atomic<bool> cancelled { false };

            Queue(ThreadPool* pool, const std::string& name)
                : pool(pool)
                , name(name)
            {
            }
        };

        struct Task
        {
            Queue* queue;
            std::function<void()> func;
        };

        // One cache line per worker; only that worker writes.
        // busy_stamp_ns is non-zero while the worker is inside process().
        struct alignas(64) WorkerState
        {
            std::atomic<u64> busy_ns { 0 };
            std::atomic<u64> busy_stamp_ns { 0 };
        };

    public:
        ThreadPool(size_t size);
        ~ThreadPool();

        static size_t getHardwareConcurrency();
        static ThreadPool& getInstance();

        int size() const;

        // Per-worker busy fraction in [0, 1] since the previous call (zeros on the
        // first call). Cheap pulse for HUDs — not a trace. Calling this updates the
        // sampling window; ~10 Hz is plenty for a graph.
        std::vector<float> utilization();

    protected:
        struct Consumer;

        void thread(size_t threadID);

        void enqueue(Queue* queue, std::function<void()>&& func);
        void enqueue_bulk(Queue* queue, const std::vector<std::function<void()>>& functions);
        void enqueue_bulk(Queue* queue, std::vector<std::function<void()>>&& functions);
        void process(Task& task);
        bool dequeue_and_process();
        void cancel(Queue* queue);
        void wait(Queue* queue);

        // Worker parking (submission / shutdown only — never on queue drain).
        void wake_one_worker();
        void wake_all_workers();
        // Cooperative waiters + zero-worker steal (submission and drain-to-zero).
        void notify_waiters();
        // Publication of new work: wake workers and cooperative stealers.
        void signal_work(bool wake_all);
        // Counter decrement used by process() and failed-publish rollback.
        // Notifies waiters iff the outstanding count reaches zero. Touches only
        // pool notify state after the sub so a waiter may destroy the queue.
        void account_completed(Queue* queue, size_t count);

    private:
        struct TaskQueue;
        alignas(64) TaskQueue* m_queue;

        alignas(64) std::atomic<bool> m_stop { false };
        // C++20 atomic wait/notify — no mutex. Two epochs keep worker parking
        // separate from cooperative completion:
        //   m_wake_epoch  — idle workers (submit / shutdown)
        //   m_wait_epoch  — ConcurrentQueue::wait() (submit for steal, drain-to-0)
        // Queue drain must not bump m_wake_epoch or every idle worker restarts
        // its backoff cycle with nothing to dequeue.
        // Intentionally signed. On Apple Clang 21 / libc++ (macOS 27.2.1),
        // s64 is long long and selects the dedicated atomic wait/notify overload.
        // With u64, notify_one() woke all 8 parked workers in our test. With s64
        // it woke 1. Recheck parked-worker wakeups before changing this type.
        alignas(64) std::atomic<s64> m_wake_epoch { 0 };
        alignas(64) std::atomic<u64> m_wait_epoch { 0 };

        std::vector<std::thread> m_threads;
        std::vector<WorkerState> m_workers;

        // Snapshot bookkeeping (touched only by utilization(), not by workers).
        std::mutex m_utilization_mutex;
        std::vector<u64> m_utilization_busy_ns;
        u64 m_utilization_stamp_ns = 0;
    };

    // ----------------------------------------------------------------------------------
    // ConcurrentQueue
    // ----------------------------------------------------------------------------------

    /*
        ConcurrentQueue is API to submit work into the ThreadPool. The tasks have no
        dependency to each other and can be executed in any order. Any number of queues
        can be created from any thread in the program. The ThreadPool is shared between
        queues.

        The ThreadPool is bounded (fixed number of worker threads). Tasks should do
        work and return so the slot is released. Brief mutex/lock scope is fine.

        When a ConcurrentQueue is created inside a pool task (nested context), it is
        pinned to that worker: enqueue() appends to a local queue and wait() drains it
        on the current thread without using the shared pool. This avoids pool deadlock
        and thread explosion from nested parallel fan-out.

        Usage example:

            // create queue
            ConcurrentQueue q;

            // submit work into the queue
            q.enqueue([]
            {
                // your stuff here..
            });

            // wait until the queue is drained
            q.wait(); // cooperative, blocking (helps pool until all tasks are complete)

    */

    class ConcurrentQueue : private NonCopyable
    {
    protected:
        ThreadPool& m_pool;
        ThreadPool::Queue m_queue;

        struct NestedQueue;
        std::unique_ptr<NestedQueue> m_nested;

        void enqueue_task(std::function<void()>&& func);
        void run_nested_task();

    public:
        ConcurrentQueue();
        ConcurrentQueue(const std::string& name);
        ConcurrentQueue(ThreadPool& pool);
        ConcurrentQueue(ThreadPool& pool, const std::string& name);
        ~ConcurrentQueue();

        template <class F, class... Args>
        void enqueue(F&& f, Args&&... args)
        {
            auto func = std::bind_front(std::forward<F>(f), std::forward<Args>(args)...);
            enqueue_task(std::move(func));
        }

        void enqueue_bulk(const std::vector<std::function<void()>>& functions);
        void enqueue_bulk(std::vector<std::function<void()>>&& functions);

        bool isNested() const { return bool(m_nested); }

        bool isCancelled() const
        {
            return m_queue.cancelled;
        }

        void steal();
        void cancel();
        void wait();
    };

    // ----------------------------------------------------------------------------------
    // SerialQueue
    // ----------------------------------------------------------------------------------

    /*
        SerialQueue is API to serialize tasks to be executed after previous task
        in the queue has completed. The tasks are NOT executed in the ThreadPool; each
        queue has it's own execution thread.

        SerialQueue and ConcurrentQueue can be freely mixed can can enqueue work to other
        queues from their tasks.

        Usage example:

            // create queue
            SerialQueue s;

            // submit work into the queue
            s.enqueue([]
            {
                // your stuff here..
            });

            // wait until the queue is drained
            s.wait(); // non-cooperative, blocking (CPU sleeps until queue is drained)

    */

    class SerialQueue : private NonCopyable
    {
    protected:
        using Task = std::function<void()>;

        std::string m_name;
        std::thread m_thread;

        alignas(64) std::atomic<bool> m_stop { false };
        alignas(64) std::atomic<size_t> m_task_counter { 0 };

        std::deque<Task> m_task_queue;
        std::mutex m_queue_mutex;
        std::mutex m_wait_mutex;
        std::condition_variable m_task_condition;
        std::condition_variable m_wait_condition;

        void thread();

    public:
        SerialQueue();
        SerialQueue(const std::string& name);
        ~SerialQueue();

        template <class F, class... Args>
        void enqueue(F&& f, Args&&... args)
        {
#if defined(MANGO_PLATFORM_EMSCRIPTEN) && !defined(__EMSCRIPTEN_PTHREADS__)
            std::invoke(std::forward<F>(f), std::forward<Args>(args)...);
#else
            std::lock_guard<std::mutex> lock(m_queue_mutex);
            m_task_queue.emplace_back(f, (args)...);
            ++m_task_counter;
            m_task_condition.notify_one();
#endif
        }

        void cancel();
        void wait();
    };

    // ----------------------------------------------------------------------------------
    // TicketQueue
    // ----------------------------------------------------------------------------------

    /*
        TicketQueue is a non-blocking serialization mechanism which allows to schedule work
        from ANY thread with deterministic order. The order is determined by a ticket based
        system; tickets are consumed in the same order they are acquired.

        Usage example:

            ConcurrentQueue q;
            TicketQueue tk;

            for (int i = 0; i < 10; ++i)
            {
                auto ticket = tk.acquire();

                q.enqueue([ticket]
                {
                    // do your heavy calculation here..

                    ticket.consume([]
                    {
                        // this work is serialized and executed in the order the tickets were acquired
                    });
                });
            }

            // wait until the queue is drained
            q.wait();

            // we know all workers have completed -> no more tickets will be consumed
            // now we wait until ticket queue is finished
            tk.wait();

    */

    class TicketQueue : private NonCopyable
    {
    protected:
        struct Task
        {
            std::atomic<int> count { 1 };
            std::function<void()> func;
            // Published by consume(), or by the last Ticket if consume() never runs.
            std::atomic<bool> ready { false };
        };

    public:
        using SharedTask = std::shared_ptr<Task>;

        class Ticket
        {
        protected:
            friend class TicketQueue;

            SharedTask task;

        public:
            Ticket();
            ~Ticket();

            Ticket(const Ticket& ticket);
            const Ticket& operator = (const Ticket& ticket);

            template <class F, class... Args>
            void consume(F&& f, Args&&... args) const
            {
                task->func = std::bind_front(std::forward<F>(f), std::forward<Args>(args)...);
                task->ready.store(true, std::memory_order_release);
                task->ready.notify_one();
            }
        };

        TicketQueue();
        ~TicketQueue();

        Ticket acquire();
        std::vector<Ticket> acquire(size_t count);
        void wait();

    protected:
        std::thread m_thread;

        alignas(64) std::atomic<bool> m_stop { false };
        alignas(64) std::atomic<size_t> m_ticket_counter { 0 };

        std::mutex m_wait_mutex;
        std::mutex m_consume_mutex;
        std::condition_variable m_wait_condition;
        std::condition_variable m_consume_condition;

        struct TaskQueue;
        alignas(64) TaskQueue* m_queue;

        bool dequeue_and_process();
    };

} // namespace mango
