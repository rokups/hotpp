// Copyright (c) 2026 the Hot++ project.
// This work is licensed under the terms of the MIT license.
// For a copy, see <https://opensource.org/licenses/MIT> or the accompanying LICENSE file.

// The suspend trampolines of task frames (include/hot/runtime/task.h). A trampoline is a
// coroutine, so this file is C++20 also in a C++17 host (src/runtime/CMakeLists.txt). The runtime
// has the one copy: a module can unload, so the code of a trampoline must not be in a module.

#include "hot/runtime/export.h"
#include "hot/runtime/scheduler.h"
#include "hot/runtime/shell.h"
#include "hot/runtime/threads.h"

#include <atomic>
#include <coroutine>
#include <cstdio>
#include <cstdlib>
#include <exception>

namespace hot
{
namespace detail
{
// The same declarations as in include/hot/runtime/task.h.
using SuspendWork = std::coroutine_handle<> (*)(void* ctx, std::coroutine_handle<> frame) noexcept;
HOT_EXPORT std::atomic<void (*)(void*)>& suspend_probe() noexcept;

namespace
{
struct Pool;

// A coroutine that loops: each resume runs one work item, then it transfers to the coroutine
// that the work returns. A work item can suspend another frame on the same thread: that frame
// gets another trampoline, because this one is busy until its work returns.
struct Trampoline
{
    struct Loop
    {
        struct promise_type
        {
            Loop get_return_object() noexcept { return {std::coroutine_handle<promise_type>::from_promise(*this)}; }
            std::suspend_always initial_suspend() const noexcept { return {}; }
            std::suspend_always final_suspend() const noexcept { return {}; }
            void return_void() const noexcept {}
            void unhandled_exception() const noexcept { std::terminate(); }
        };
        std::coroutine_handle<promise_type> h;
    };
    struct Step
    {
        Trampoline* t;
        bool await_ready() const noexcept { return false; }
        std::coroutine_handle<> await_suspend(std::coroutine_handle<>) const noexcept;
        void await_resume() const noexcept {}
    };
    static Loop run(Trampoline* t)
    {
        for (;;)
            co_await Step{t};
    }

    SuspendWork work = nullptr;
    void* ctx = nullptr;
    std::coroutine_handle<> frame;
    Pool* pool;
    Trampoline* next_free = nullptr;
    std::coroutine_handle<> loop;
    explicit Trampoline(Pool* p) : pool(p), loop(run(this).h) {}
    Trampoline(const Trampoline&) = delete;
    Trampoline& operator=(const Trampoline&) = delete;
    ~Trampoline() { loop.destroy(); } // the thread ends: the loop is suspended
};

// The free trampolines of one thread. A busy trampoline is not in the list.
struct Pool
{
    Trampoline* free = nullptr;
    Pool() = default;
    Pool(const Pool&) = delete;
    Pool& operator=(const Pool&) = delete;
    ~Pool()
    {
        while (Trampoline* t = free)
        {
            free = t->next_free;
            delete t;
        }
    }
};

std::atomic<uint32_t> g_works{0};

std::coroutine_handle<> Trampoline::Step::await_suspend(std::coroutine_handle<>) const noexcept
{
    // The frame of the work is suspended, and only this thread can use it until the work
    // publishes the suspension. After the publication the work does not touch that frame.
    Trampoline& s = *t;
    g_works.fetch_add(1);
    std::coroutine_handle<> next = s.work(s.ctx, s.frame); // noexcept
    g_works.fetch_sub(1);
    s.next_free = s.pool->free; // free again: nothing runs on this thread until the transfer
    s.pool->free = &s;
    // The returned handle goes into the frame of the trampoline. That frame lives.
    return next ? next : std::noop_coroutine();
}
} // namespace

uint32_t suspend_work_count() noexcept
{
    return g_works.load();
}

void leave_suspend_work() noexcept
{
    g_works.fetch_sub(1);
}

void enter_suspend_work() noexcept
{
    g_works.fetch_add(1);
}

HOT_EXPORT std::coroutine_handle<> after_suspend(SuspendWork work, void* ctx, std::coroutine_handle<> frame) noexcept
{
    thread_local Pool pool;
    Trampoline* t = pool.free;
    if (t)
        pool.free = t->next_free;
    else
        t = new Trampoline(&pool); // noexcept: no memory ends the process
    t->work = work;
    t->ctx = ctx;
    t->frame = frame;
    if (void (*probe)(void*) = suspend_probe().load(std::memory_order_acquire))
        probe(frame.address());
    return t->loop;
}

HOT_EXPORT std::atomic<void (*)(void*)>& suspend_probe() noexcept
{
    static std::atomic<void (*)(void*)> probe{nullptr};
    return probe;
}

// The C++17 part of the runtime (threads.cpp) refers to this function. Thus a host that does not
// use Task in its own code also links this file, and a script with async methods finds the export.
void* frame_reaper_link() noexcept
{
    return reinterpret_cast<void*>(&after_suspend);
}

// The frames of value objects (TaskPromiseBase::obj). They are here, not in threads.cpp: this file
// is C++20 also in a C++17 host, and the functions need the task types.
// The list of the frames of objects without a hold (TaskPromiseBase::obj in task.h), under task_mutex().
HOT_EXPORT TaskPromiseBase*& object_tasks()
{
    static TaskPromiseBase* head = nullptr;
    return head;
}
HOT_EXPORT void watch_object(TaskPromiseBase& p, ShellCore* obj) noexcept
{
    std::lock_guard<std::mutex> lock(task_mutex());
    p.obj = obj;
    p.obj_next = object_tasks();
    if (p.obj_next)
        p.obj_next->obj_prev = &p;
    object_tasks() = &p;
    obj->has_tasks = true;
}
// The tasks of "obj" end through the reload guard path: each resume sees "gone" and completes
// the frame with TaskFail::ObjectGone. The frame stays: its owner destroys it as before.
HOT_EXPORT void end_object_tasks(ShellCore* obj) noexcept
{
    std::unique_lock<std::mutex> lock(task_mutex());
    // True while "p" is a frame of "obj" in the list. The wait cannot read a destroyed frame.
    const auto linked = [&](const TaskPromiseBase* p)
    {
        for (const TaskPromiseBase* q = object_tasks(); q; q = q->obj_next)
            if (q == p)
                return q->obj == obj;
        return false;
    };
    for (TaskPromiseBase* p = object_tasks(); p;)
    {
        if (p->obj != obj)
        {
            p = p->obj_next;
            continue;
        }
        if (p->runs_on_this_thread())
        {
            // shortcut: the process stops; upgrade when a script needs it: defer the cell destroy to the next suspension.
            std::fprintf(stderr, "[script] FATAL: the object of the running task '%s' was destroyed by the task\n",
                p->what ? p->what : "?");
            std::abort();
        }
        if (p->running.load() || host_suspend_elsewhere(p))
        {
            // Another thread runs the frame: wait until it suspends or ends, as detach_frame does.
            task_waiters().fetch_add(1);
            task_cv().wait(lock, [&] { return !linked(p) || (!p->running.load() && !host_suspend_elsewhere(p)); });
            task_waiters().fetch_sub(1);
            p = object_tasks(); // the list changed during the wait
            continue;
        }
        TaskPromiseBase* next = p->obj_next;
        p->gone.store(true, std::memory_order_relaxed);
        unwatch_object(*p);
        if (p->parked_in) // a timer of the frame is due at once: the next tick ends the frame
            p->parked_in->notify();
        p = next;
    }
}
} // namespace detail
} // namespace hot
