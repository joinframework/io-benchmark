#pragma once

// Cross-thread task queue for the libraries that have no native post (libuv, libev): an intrusive lock-free MPSC
// stack, pushed by any thread and drained in FIFO order by the loop thread when its async watcher fires.

#include "common/scenarios.hpp"

#include <atomic>

struct QueuedTask : TaskBase
{
    QueuedTask* next = nullptr;
};

class TaskQueue
{
public:
    /// any thread: enqueue a task.
    void push (QueuedTask& task) noexcept
    {
        QueuedTask* head = _head.load (std::memory_order_relaxed);
        do
        {
            task.next = head;
        } while (!_head.compare_exchange_weak (head, &task, std::memory_order_release, std::memory_order_relaxed));
    }

    /// loop thread: run every queued task in submission order.
    void drain () noexcept
    {
        QueuedTask* list = _head.exchange (nullptr, std::memory_order_acquire);
        QueuedTask* fifo = nullptr;
        while (list)
        {
            QueuedTask* next = list->next;
            list->next = fifo;
            fifo = list;
            list = next;
        }
        while (fifo)
        {
            // read the link first: the task may be released as soon as it has run.
            QueuedTask* next = fifo->next;
            fifo->fn (fifo);
            fifo = next;
        }
    }

private:
    std::atomic<QueuedTask*> _head{nullptr};
};
