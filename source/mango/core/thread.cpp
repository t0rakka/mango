/*
    MANGO Multimedia Development Platform
    Copyright (C) 2012-2026 Twilight Finland 3D Oy Ltd. All rights reserved.
*/
#include <chrono>
#include <deque>
#include <iterator>
#include <mango/core/system.hpp>
#include <mango/core/thread.hpp>
#include "../../external/concurrentqueue/concurrentqueue.h"
#include "../../external/concurrentqueue/readerwriterqueue.h"

using std::chrono::steady_clock;
using std::chrono::duration_cast;
using std::chrono::microseconds;
using std::chrono::milliseconds;

// ------------------------------------------------------------
// thread affinity
// ------------------------------------------------------------

#if defined(MANGO_PLATFORM_LINUX) || defined(MANGO_PLATFORM_BSD)

#include <pthread.h>

    template <typename H>
    static void set_thread_affinity(H handle, int processor)
    {
        cpu_set_t cpuset;

        CPU_ZERO(&cpuset);
        CPU_SET(processor, &cpuset);
        pthread_setaffinity_np(handle, sizeof(cpu_set_t), &cpuset);
    }

    static void set_current_thread_affinity(int processor)
    {
        set_thread_affinity(pthread_self(), processor);
    }

#elif defined(MANGO_PLATFORM_WINDOWS)

    template <typename H>
    static void set_thread_affinity(H handle, int processor)
    {
        SetThreadAffinityMask(handle, DWORD_PTR(1) << processor);
    }

    static void set_current_thread_affinity(int processor)
    {
        set_thread_affinity(GetCurrentThread(), processor);
    }

#else

    template <typename H>
    static void set_thread_affinity(H handle, int processor)
    {
        MANGO_UNREFERENCED(handle);
        MANGO_UNREFERENCED(processor);
    }

    static void set_current_thread_affinity(int processor)
    {
        MANGO_UNREFERENCED(processor);
    }

#endif

// MinGW usually uses winpthreads as std::thread backend, so we need
// to convert winpthreads' pthread_t to Win32 HANDLE.
#if defined(__WINPTHREADS_VERSION)

#include <pthread.h>

    static auto get_native_handle(std::thread& t)
    {
        // Note: this function is documented as private.
        return pthread_gethandle(t.native_handle());
    }

#else

    static auto get_native_handle(std::thread& t)
    {
        return t.native_handle();
    }

#endif

namespace mango
{

    // ------------------------------------------------------------
    // ThreadPool
    // ------------------------------------------------------------

    struct ThreadPool::TaskQueue
    {
        using Task = ThreadPool::Task;
        moodycamel::ConcurrentQueue<Task> tasks;
    };

    struct ThreadPool::Consumer
    {
        moodycamel::ConsumerToken token;

        Consumer(TaskQueue& queue)
            : token(queue.tasks)
        {
        }
    };

    ThreadPool::ThreadPool(size_t size)
        : m_queue(nullptr)
        , m_threads(size)
        , m_workers(size)
        , m_utilization_busy_ns(size, 0)
    {
        m_queue = new TaskQueue;

        // NOTE: let OS scheduler shuffle tasks as it sees fit
        //       this gives better performance overall UNTIL we have some practical
        //       use for the affinity (eg. dependent tasks using same cache)
        const bool affinity = false; //std::thread::hardware_concurrency() > 1;
        if (affinity)
        {
            set_current_thread_affinity(0);
        }

        for (size_t i = 0; i < size; ++i)
        {
            m_threads[i] = std::thread([this, i]
            {
                thread(i);
            });

#if defined(MANGO_PLATFORM_WINDOWS)
            constexpr u32 CPUsPerGroup = 64;

            if (getHardwareConcurrency() > CPUsPerGroup)
            {
                // Work around Windows 64 logical processor per ProcessorGroup limitation
                WORD groupIndex = WORD(i / CPUsPerGroup);
                KAFFINITY mask  = KAFFINITY(1ull << (i % CPUsPerGroup));

                GROUP_AFFINITY group{};
                group.Group = groupIndex;
                group.Mask  = mask;

                auto handle = get_native_handle(m_threads[i]);
                SetThreadGroupAffinity(handle, &group, nullptr);
            }
#endif

            if (affinity)
            {
                set_thread_affinity(get_native_handle(m_threads[i]), int(i + 1));
            }
        }
    }

    ThreadPool::~ThreadPool()
    {
        m_stop.store(true, std::memory_order_release);
        wake_all_workers();
        notify_waiters();

        for (auto& thread : m_threads)
        {
            thread.join();
        }

        delete m_queue;
    }

    size_t ThreadPool::getHardwareConcurrency()
    {
#if defined(MANGO_WEBGPU_THREADS)
        return MANGO_WEBGPU_THREADS;
#else
        return std::max(std::thread::hardware_concurrency(), 1u);
#endif
    }

    ThreadPool& ThreadPool::getInstance()
    {
        return getSystemContext().thread_pool;
    }

    int ThreadPool::size() const
    {
        return int(m_threads.size());
    }

    namespace
    {
        thread_local int g_thread_pool_depth { 0 };

        struct ThreadPoolDepthGuard
        {
            ThreadPoolDepthGuard() { ++g_thread_pool_depth; }
            ~ThreadPoolDepthGuard() { --g_thread_pool_depth; }
        };

        static u64 steady_ns()
        {
            return u64(duration_cast<std::chrono::nanoseconds>(
                steady_clock::now().time_since_epoch()).count());
        }

        // Worker idle backoff: brief pause/yield, then park on atomic wait.
        // Wake is epoch + notify (no timed wait — avoids libc++ /
        // pthread_cond_timedwait aborts after long uptime / sleep-wake on macOS).
        constexpr auto kPauseFor = microseconds(32);
        constexpr auto kYieldFor = microseconds(256);

        // Cooperative wait: steal, then brief spin/yield, then park on the wait
        // epoch until new work appears (steal) or the queue drains to zero.
        constexpr u32 kCoopPauseSpins = 64;
        constexpr u32 kCoopYieldSpins = 256;
    }

    void ThreadPool::wake_one_worker()
    {
        m_wake_epoch.fetch_add(1, std::memory_order_release);
        m_wake_epoch.notify_one();
    }

    void ThreadPool::wake_all_workers()
    {
        m_wake_epoch.fetch_add(1, std::memory_order_release);
        m_wake_epoch.notify_all();
    }

    void ThreadPool::notify_waiters()
    {
        m_wait_epoch.fetch_add(1, std::memory_order_release);
        m_wait_epoch.notify_all();
    }

    void ThreadPool::signal_work(bool wake_all)
    {
        if (wake_all)
            wake_all_workers();
        else
            wake_one_worker();

        // Waiters steal for forward progress (required when the pool has zero
        // workers). Submission must not take a mutex.
        notify_waiters();
    }

    void ThreadPool::account_completed(Queue* queue, size_t count)
    {
        // Last outstanding task: wake cooperative waiters only. Never bump
        // m_wake_epoch here — idle workers have nothing to dequeue.
        if (queue->task_counter.fetch_sub(count, std::memory_order_acq_rel) == count)
            notify_waiters();
    }

    std::vector<float> ThreadPool::utilization()
    {
        const size_t n = m_workers.size();
        std::vector<float> result(n, 0.0f);

        const u64 now_ns = steady_ns();

        std::lock_guard<std::mutex> lock(m_utilization_mutex);

        if (m_utilization_stamp_ns == 0)
        {
            // Open the sampling window; first pulse is always zero.
            for (size_t i = 0; i < n; ++i)
            {
                u64 busy = m_workers[i].busy_ns.load(std::memory_order_relaxed);
                const u64 stamp = m_workers[i].busy_stamp_ns.load(std::memory_order_relaxed);
                // stamp can exceed now_ns if the worker started after our sample time.
                if (stamp && stamp <= now_ns)
                    busy += now_ns - stamp;
                m_utilization_busy_ns[i] = busy;
            }
            m_utilization_stamp_ns = now_ns;
            return result;
        }

        const u64 wall_ns = now_ns - m_utilization_stamp_ns;
        if (!wall_ns)
            return result;

        for (size_t i = 0; i < n; ++i)
        {
            u64 busy = m_workers[i].busy_ns.load(std::memory_order_relaxed);
            const u64 stamp = m_workers[i].busy_stamp_ns.load(std::memory_order_relaxed);
            if (stamp && stamp <= now_ns)
                busy += now_ns - stamp;

            // Never let the accumulated sample regress (stamp clear/race windows).
            if (busy < m_utilization_busy_ns[i])
                busy = m_utilization_busy_ns[i];

            const u64 delta = busy - m_utilization_busy_ns[i];
            m_utilization_busy_ns[i] = busy;

            float u = float(delta) / float(wall_ns);
            if (u < 0.0f) u = 0.0f;
            if (u > 1.0f) u = 1.0f;
            result[i] = u;
        }

        m_utilization_stamp_ns = now_ns;
        return result;
    }

    void ThreadPool::thread(size_t threadID)
    {
        std::string name = fmt::format("TP#{:03}", threadID + 1);
        TraceThread th(name);

        Consumer consumer(*m_queue);
        WorkerState& worker = m_workers[threadID];

        auto idle_start = steady_clock::now();

        while (!m_stop.load(std::memory_order_relaxed))
        {
            Task task;
            if (m_queue->tasks.try_dequeue(consumer.token, task))
            {
                const u64 t0 = steady_ns();
                worker.busy_stamp_ns.store(t0, std::memory_order_relaxed);

                process(task);

                const u64 t1 = steady_ns();
                worker.busy_stamp_ns.store(0, std::memory_order_relaxed);
                worker.busy_ns.fetch_add(t1 - t0, std::memory_order_relaxed);

                idle_start = steady_clock::now();
            }
            else
            {
                const auto seen_epoch = m_wake_epoch.load(std::memory_order_acquire);

                const auto idle = steady_clock::now() - idle_start;
                if (idle < kPauseFor)
                {
                    pause();
                }
                else if (idle < kYieldFor)
                {
                    std::this_thread::yield();
                }
                else if (m_queue->tasks.try_dequeue(consumer.token, task))
                {
                    // Work arrived between the top-of-loop try and parking.
                    const u64 t0 = steady_ns();
                    worker.busy_stamp_ns.store(t0, std::memory_order_relaxed);

                    process(task);

                    const u64 t1 = steady_ns();
                    worker.busy_stamp_ns.store(0, std::memory_order_relaxed);
                    worker.busy_ns.fetch_add(t1 - t0, std::memory_order_relaxed);

                    idle_start = steady_clock::now();
                }
                else if (!m_stop.load(std::memory_order_acquire))
                {
                    // If the producer bumped the epoch after seen_epoch was loaded,
                    // wait returns immediately — no lost wakeup.
                    m_wake_epoch.wait(seen_epoch, std::memory_order_acquire);
                    idle_start = steady_clock::now();
                }
            }
        }
    }

    void ThreadPool::enqueue(Queue* queue, std::function<void()>&& func)
    {
        Task task
        {
            .queue = queue,
            .func = std::move(func)
        };

        // Account only after the task object exists; roll back if publish fails.
        queue->task_counter.fetch_add(1, std::memory_order_relaxed);
        if (!m_queue->tasks.enqueue(std::move(task)))
        {
            account_completed(queue, 1);
            MANGO_EXCEPTION("[ThreadPool] Failed to enqueue task.");
        }

        signal_work(false);
    }

    void ThreadPool::enqueue_bulk(Queue* queue, const std::vector<std::function<void()>>& functions)
    {
        const size_t count = functions.size();
        if (!count)
            return;

        // Build the task array before touching the counter so a throwing
        // callable copy cannot leave outstanding work.
        std::vector<Task> tasks;
        tasks.reserve(count);
        for (size_t i = 0; i < count; ++i)
        {
            tasks.push_back(Task
            {
                .queue = queue,
                .func = functions[i]
            });
        }

        queue->task_counter.fetch_add(count, std::memory_order_relaxed);
        if (!m_queue->tasks.enqueue_bulk(std::make_move_iterator(tasks.begin()), count))
        {
            account_completed(queue, count);
            MANGO_EXCEPTION("[ThreadPool] Failed to enqueue bulk tasks.");
        }

        signal_work(true);
    }

    void ThreadPool::enqueue_bulk(Queue* queue, std::vector<std::function<void()>>&& functions)
    {
        const size_t count = functions.size();
        if (!count)
            return;

        std::vector<Task> tasks;
        tasks.reserve(count);
        for (size_t i = 0; i < count; ++i)
        {
            tasks.push_back(Task
            {
                .queue = queue,
                .func = std::move(functions[i])
            });
        }
        functions.clear();

        queue->task_counter.fetch_add(count, std::memory_order_relaxed);
        if (!m_queue->tasks.enqueue_bulk(std::make_move_iterator(tasks.begin()), count))
        {
            account_completed(queue, count);
            MANGO_EXCEPTION("[ThreadPool] Failed to enqueue bulk tasks.");
        }

        signal_work(true);
    }

    void ThreadPool::process(Task& task)
    {
        Queue* queue = task.queue;

        ThreadPoolDepthGuard guard;

        // Always complete accounting, even if the callable throws.
        struct Complete
        {
            ThreadPool* pool;
            Queue* queue;
            ~Complete()
            {
                pool->account_completed(queue, 1);
            }
        } complete { this, queue };

        if (!queue->cancelled)
        {
            if (queue->name.empty())
            {
                task.func();
            }
            else
            {
                Trace trace("Task", queue->name);
                task.func();
            }
        }
    }

    bool ThreadPool::dequeue_and_process()
    {
        Task task;
        if (m_queue->tasks.try_dequeue(task))
        {
            process(task);
            return true;
        }

        return false;
    }

    void ThreadPool::wait(Queue* queue)
    {
        u32 spins = 0;
        while (queue->task_counter.load(std::memory_order_acquire) > 0)
        {
            if (dequeue_and_process())
            {
                spins = 0;
                continue;
            }

            // Remaining work is running on workers (or will be). Avoid burning a
            // core: brief pause/yield, then park until new work (steal) or drain.
            if (spins < kCoopPauseSpins)
            {
                pause();
                ++spins;
            }
            else if (spins < kCoopYieldSpins)
            {
                std::this_thread::yield();
                ++spins;
            }
            else
            {
                const u64 seen = m_wait_epoch.load(std::memory_order_acquire);
                if (queue->task_counter.load(std::memory_order_acquire) == 0)
                    break;
                if (dequeue_and_process())
                {
                    spins = 0;
                    continue;
                }
                m_wait_epoch.wait(seen, std::memory_order_acquire);
                spins = 0;
            }
        }
    }

    void ThreadPool::cancel(Queue* queue)
    {
        queue->cancelled = true;
        wait(queue);
        queue->cancelled = false;
    }

    // ------------------------------------------------------------
    // ConcurrentQueue
    // ------------------------------------------------------------

    struct ConcurrentQueue::NestedQueue
    {
        std::deque<std::function<void()>> tasks;
    };

    void ConcurrentQueue::enqueue_task(std::function<void()>&& func)
    {
        if (m_nested)
        {
            // Increment only after a successful push so a throwing move cannot
            // leave the counter permanently elevated.
            m_nested->tasks.emplace_back(std::move(func));
            ++m_queue.task_counter;
            return;
        }

        m_pool.enqueue(&m_queue, std::move(func));
    }

    void ConcurrentQueue::enqueue_bulk(const std::vector<std::function<void()>>& functions)
    {
        if (m_nested)
        {
            const size_t count = functions.size();
            if (!count)
                return;
            m_nested->tasks.insert(m_nested->tasks.end(), functions.begin(), functions.end());
            m_queue.task_counter += count;
            return;
        }

        m_pool.enqueue_bulk(&m_queue, functions);
    }

    void ConcurrentQueue::enqueue_bulk(std::vector<std::function<void()>>&& functions)
    {
        if (m_nested)
        {
            const size_t count = functions.size();
            if (!count)
                return;
            m_nested->tasks.insert(m_nested->tasks.end(),
                std::make_move_iterator(functions.begin()),
                std::make_move_iterator(functions.end()));
            functions.clear();
            m_queue.task_counter += count;
            return;
        }

        m_pool.enqueue_bulk(&m_queue, std::move(functions));
    }

    void ConcurrentQueue::run_nested_task()
    {
        auto func = std::move(m_nested->tasks.front());
        m_nested->tasks.pop_front();

        ThreadPoolDepthGuard guard;

        struct Complete
        {
            ThreadPool::Queue* queue;
            ~Complete() { --queue->task_counter; }
        } complete { &m_queue };

        if (!m_queue.cancelled)
        {
            if (m_queue.name.empty())
            {
                func();
            }
            else
            {
                Trace trace("Task", m_queue.name);
                func();
            }
        }
    }

    ConcurrentQueue::ConcurrentQueue()
        : m_pool(ThreadPool::getInstance())
        , m_queue(&m_pool, "")
    {
        if (g_thread_pool_depth > 0)
        {
            m_nested = std::make_unique<NestedQueue>();
        }
        // Nested queues stay local; no wake — nothing was submitted yet.
    }

    ConcurrentQueue::ConcurrentQueue(const std::string& name)
        : m_pool(ThreadPool::getInstance())
        , m_queue(&m_pool, name)
    {
        if (g_thread_pool_depth > 0)
        {
            m_nested = std::make_unique<NestedQueue>();
        }
        // Nested queues stay local; no wake — nothing was submitted yet.
    }

    ConcurrentQueue::ConcurrentQueue(ThreadPool& pool)
        : m_pool(pool)
        , m_queue(&m_pool, "")
    {
        if (g_thread_pool_depth > 0)
        {
            m_nested = std::make_unique<NestedQueue>();
        }
        // Nested queues stay local; no wake — nothing was submitted yet.
    }

    ConcurrentQueue::ConcurrentQueue(ThreadPool& pool, const std::string& name)
        : m_pool(pool)
        , m_queue(&m_pool, name)
    {
        if (g_thread_pool_depth > 0)
        {
            m_nested = std::make_unique<NestedQueue>();
        }
        // Nested queues stay local; no wake — nothing was submitted yet.
    }

    ConcurrentQueue::~ConcurrentQueue()
    {
        wait();
    }

    void ConcurrentQueue::steal()
    {
        if (m_nested)
        {
            if (!m_nested->tasks.empty())
            {
                run_nested_task();
            }

            return;
        }

        m_pool.dequeue_and_process();
    }

    void ConcurrentQueue::cancel()
    {
        m_queue.cancelled = true;
        wait();
        m_queue.cancelled = false;
    }

    void ConcurrentQueue::wait()
    {
        if (m_nested)
        {
            while (m_queue.task_counter > 0)
            {
                run_nested_task();
            }

            return;
        }

        m_pool.wait(&m_queue);
    }

    // ------------------------------------------------------------
    // SerialQueue
    // ------------------------------------------------------------

    SerialQueue::SerialQueue()
        : SerialQueue("serial.default")
    {
    }

    SerialQueue::SerialQueue(const std::string& name)
        : m_name(name)
    {
#if !defined(MANGO_PLATFORM_EMSCRIPTEN) || defined(__EMSCRIPTEN_PTHREADS__)
        m_thread = std::thread([this] {
            thread();
        });
#endif
    }

    SerialQueue::~SerialQueue()
    {
        if (m_thread.joinable())
        {
            wait();

            std::unique_lock<std::mutex> queue_lock(m_queue_mutex);
            m_stop = true;
            queue_lock.unlock();

            m_task_condition.notify_one();
            m_thread.join();
        }
    }

    void SerialQueue::thread()
    {
        while (!m_stop.load(std::memory_order_relaxed))
        {
            std::unique_lock<std::mutex> queue_lock(m_queue_mutex);
            if (m_task_counter > 0)
            {
                auto task = std::move(m_task_queue.front());
                m_task_queue.pop_front();
                queue_lock.unlock();

                task();

                std::lock_guard<std::mutex> wait_lock(m_wait_mutex);
                --m_task_counter;
                if (m_task_counter == 0)
                {
                    m_wait_condition.notify_all();
                }
            }
            else
            {
                m_wait_condition.notify_all();
                m_task_condition.wait(queue_lock, [this] { return m_stop || m_task_counter; });
            }
        }
    }

    void SerialQueue::cancel()
    {
        std::lock_guard<std::mutex> queue_lock(m_queue_mutex);
        m_task_counter -= m_task_queue.size();
        m_task_queue.clear();
    }

    void SerialQueue::wait()
    {
        std::unique_lock<std::mutex> wait_lock(m_wait_mutex);
        m_wait_condition.wait(wait_lock, [this] { return !m_task_counter.load(std::memory_order_relaxed); });
    }

    // ------------------------------------------------------------
    // TicketQueue::Ticket
    // ------------------------------------------------------------

    TicketQueue::Ticket::Ticket()
        : task(std::make_shared<Task>())
    {
    }

    TicketQueue::Ticket::~Ticket()
    {
        if (!--task->count)
        {
            // Dropped without consume(): let the ticket thread move on.
            if (!task->ready.load(std::memory_order_relaxed))
            {
                task->ready.store(true, std::memory_order_release);
                task->ready.notify_one();
            }
        }
    }

    TicketQueue::Ticket::Ticket(const Ticket& ticket)
    {
        task = ticket.task;
        task->count++;
    }

    const TicketQueue::Ticket& TicketQueue::Ticket::operator = (const Ticket& ticket)
    {
        if (this != &ticket)
        {
            if (!--task->count)
            {
                if (!task->ready.load(std::memory_order_relaxed))
                {
                    task->ready.store(true, std::memory_order_release);
                    task->ready.notify_one();
                }
            }

            task = ticket.task;
            task->count++;
        }

        return *this;
    }

    // ------------------------------------------------------------
    // TicketQueue
    // ------------------------------------------------------------

    struct TicketQueue::TaskQueue
    {
        using Task = TicketQueue::SharedTask;
        moodycamel::ReaderWriterQueue<Task> tasks;
    };

    TicketQueue::TicketQueue()
        : m_queue(nullptr)
    {
        m_queue = new TaskQueue();
        m_thread = std::thread([this]
        {
            while (!m_stop.load(std::memory_order_relaxed))
            {
                if (!dequeue_and_process())
                {
                    std::unique_lock<std::mutex> lock(m_consume_mutex);
                    m_consume_condition.wait(lock, [this] { return m_stop || m_queue->tasks.peek(); });
                }
            }
        });
    }

    TicketQueue::~TicketQueue()
    {
        wait();

        std::unique_lock<std::mutex> lock(m_consume_mutex);
        m_stop = true;
        lock.unlock();
        m_consume_condition.notify_one();

        m_thread.join();
        delete m_queue;
    }

    bool TicketQueue::dequeue_and_process()
    {
        bool processed = false;

        SharedTask task;
        if (m_queue->tasks.try_dequeue(task))
        {
            // Already published: a load. Otherwise block on this ticket only.
            if (!task->ready.load(std::memory_order_acquire))
            {
                task->ready.wait(false, std::memory_order_acquire);
            }

            if (task->func)
            {
                task->func();
            }

            std::lock_guard<std::mutex> wait_lock(m_wait_mutex);
            if (!--m_ticket_counter)
            {
                m_wait_condition.notify_one();
            }

            processed = true;
        }

        return processed;
    }

    TicketQueue::Ticket TicketQueue::acquire()
    {
        Ticket ticket;
        {
            std::lock_guard<std::mutex> wait_lock(m_wait_mutex);
            ++m_ticket_counter;
            m_queue->tasks.enqueue(ticket.task);
        }

        // Same mutex the consumer holds across its empty-queue wait, so the
        // notify cannot land between the predicate check and the sleep.
        std::lock_guard<std::mutex> lock(m_consume_mutex);
        m_consume_condition.notify_one();
        return ticket;
    }

    std::vector<TicketQueue::Ticket> TicketQueue::acquire(size_t count)
    {
        std::vector<TicketQueue::Ticket> tickets(count);
        {
            std::lock_guard<std::mutex> wait_lock(m_wait_mutex);
            m_ticket_counter += count;

            for (size_t i = 0; i < count; ++i)
            {
                m_queue->tasks.enqueue(tickets[i].task);
            }
        }

        std::lock_guard<std::mutex> lock(m_consume_mutex);
        m_consume_condition.notify_one();

        return tickets;
    }

    void TicketQueue::wait()
    {
        std::unique_lock<std::mutex> wait_lock(m_wait_mutex);
        m_wait_condition.wait(wait_lock, [this] { return !m_ticket_counter.load(std::memory_order_relaxed); });
    }

} // namespace mango
