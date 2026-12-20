/**
 * MIT License
 *
 * Copyright (c) 2026 Mathieu Rabine
 *
 * Permission is hereby granted, free of charge, to any person obtaining a copy
 * of this software and associated documentation files (the "Software"), to deal
 * in the Software without restriction, including without limitation the rights
 * to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
 * copies of the Software, and to permit persons to whom the Software is
 * furnished to do so, subject to the following conditions:
 *
 * The above copyright notice and this permission notice shall be included in all
 * copies or substantial portions of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
 * IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
 * AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
 * LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
 * OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
 * SOFTWARE.
 */

#ifndef IO_BENCH_TASK_QUEUE_HPP
#define IO_BENCH_TASK_QUEUE_HPP

// bench.
#include <common/scenarios.hpp>

// C++.
#include <atomic>

namespace bench
{
    /**
     * @brief task linked in a task queue.
     */
    struct QueuedTask : TaskBase
    {
        QueuedTask* next = nullptr; /**< next queued task. */
    };

    /**
     * @brief intrusive lock-free MPSC task queue.
     */
    class TaskQueue final
    {
    public:
        /**
         * @brief create instance.
         */
        TaskQueue () = default;

        /**
         * @brief copy constructor.
         * @param other other object to copy.
         */
        TaskQueue (const TaskQueue& other) = delete;

        /**
         * @brief copy assignment operator.
         * @param other other object to copy.
         * @return current object.
         */
        TaskQueue& operator= (const TaskQueue& other) = delete;

        /**
         * @brief move constructor.
         * @param other other object to move.
         */
        TaskQueue (TaskQueue&& other) = delete;

        /**
         * @brief move assignment operator.
         * @param other other object to move.
         * @return current object.
         */
        TaskQueue& operator= (TaskQueue&& other) = delete;

        /**
         * @brief destroy instance.
         */
        ~TaskQueue () = default;

        /**
         * @brief enqueue a task.
         * @param task task to enqueue.
         */
        void push (QueuedTask& task) noexcept
        {
            QueuedTask* head = _head.load (std::memory_order_relaxed);
            do
            {
                task.next = head;
            }
            while (!_head.compare_exchange_weak (head, &task, std::memory_order_release, std::memory_order_relaxed));
        }

        /**
         * @brief run every queued task in submission order.
         */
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
                QueuedTask* next = fifo->next;
                fifo->fn (fifo);
                fifo = next;
            }
        }

    private:
        /// head of the pushed tasks.
        std::atomic<QueuedTask*> _head{nullptr};
    };
}

#endif
