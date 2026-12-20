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

#ifndef IO_BENCH_ADAPTERS_REACTOR_LIBEV_HPP
#define IO_BENCH_ADAPTERS_REACTOR_LIBEV_HPP

// bench.
#include <common/reactor_scenarios.hpp>
#include <common/task_queue.hpp>

// Libraries.
#include <ev.h>

// C++.
#include <memory>
#include <vector>
#include <cerrno>

namespace bench
{
    /**
     * @brief libev reactor adapter base.
     */
    template <typename Derived>
    class LibevReactorBase
    {
    public:
        /// posted task.
        using Task = QueuedTask;

        /**
         * @brief watched descriptor.
         */
        struct Watch
        {
            ev_io io{};                 /**< libev watcher. */
            int fd = -1;                /**< watched descriptor. */
            int events = 0;             /**< watched libev events. */
            ReadyCallback cb = nullptr; /**< readiness callback. */
            void* ctx = nullptr;        /**< callback context. */
        };

        /**
         * @brief create instance.
         */
        LibevReactorBase ()
        {
            _loop = ev_loop_new (Derived::backend | EVFLAG_NOENV);
            if (!_loop || ev_backend (_loop) != Derived::backend)
            {
                fatal ("ev_loop_new", ENOTSUP);
            }
            ev_async_init (&_async, &LibevReactorBase::onAsync);
            _async.data = this;
            ev_async_start (_loop, &_async);

            _thread.start ([this] {
                ev_run (_loop, 0);
            });
        }

        /**
         * @brief copy constructor.
         * @param other other object to copy.
         */
        LibevReactorBase (const LibevReactorBase& other) = delete;

        /**
         * @brief copy assignment operator.
         * @param other other object to copy.
         * @return current object.
         */
        LibevReactorBase& operator= (const LibevReactorBase& other) = delete;

        /**
         * @brief move constructor.
         * @param other other object to move.
         */
        LibevReactorBase (LibevReactorBase&& other) = delete;

        /**
         * @brief move assignment operator.
         * @param other other object to move.
         * @return current object.
         */
        LibevReactorBase& operator= (LibevReactorBase&& other) = delete;

        /**
         * @brief destroy instance.
         */
        ~LibevReactorBase ()
        {
            Task stop;
            stop.ctx = this;
            stop.fn = [] (TaskBase* base) {
                ev_break (static_cast<LibevReactorBase*> (base->ctx)->_loop, EVBREAK_ALL);
            };
            post (stop);
            _thread.join ();
            for (auto& watch : _watches)
            {
                ev_io_stop (_loop, &watch->io);
            }
            _watches.clear ();
            ev_async_stop (_loop, &_async);
            ev_loop_destroy (_loop);
        }

        /**
         * @brief get the loop thread.
         * @return loop thread.
         */
        const LoopThread& thread () const noexcept
        {
            return _thread;
        }

        /**
         * @brief post a task to the loop.
         * @param task task to post.
         * @return true if posted.
         */
        bool post (Task& task)
        {
            _queue.push (task);
            ev_async_send (_loop, &_async);
            return true;
        }

        /**
         * @brief watch a descriptor.
         * @param fd descriptor.
         * @param read watch for reading.
         * @param write watch for writing.
         * @param cb readiness callback.
         * @param ctx callback context.
         * @return watch.
         */
        Watch* watch (int fd, bool read, bool write, ReadyCallback cb, void* ctx)
        {
            auto watch = std::make_unique<Watch> ();
            watch->fd = fd;
            watch->cb = cb;
            watch->ctx = ctx;
            ev_io_init (&watch->io, &LibevReactorBase::onIo, fd, 0);
            watch->io.data = watch.get ();
            _watches.push_back (std::move (watch));
            want (_watches.back ().get (), read, write);
            return _watches.back ().get ();
        }

        /**
         * @brief change the watched events.
         * @param watch watch.
         * @param read watch for reading.
         * @param write watch for writing.
         */
        void want (Watch* watch, bool read, bool write)
        {
            const int events = (read ? EV_READ : 0) | (write ? EV_WRITE : 0);
            if (events == watch->events)
            {
                return;
            }
            ev_io_stop (_loop, &watch->io);
            if (events != 0)
            {
                ev_io_set (&watch->io, watch->fd, events);
                ev_io_start (_loop, &watch->io);
            }
            watch->events = events;
        }

    private:
        /**
         * @brief drain the task queue.
         * @param loop libev loop.
         * @param w async watcher.
         * @param revents libev events.
         */
        static void onAsync ([[maybe_unused]] struct ev_loop* loop, ev_async* w, [[maybe_unused]] int revents)
        {
            static_cast<LibevReactorBase*> (w->data)->_queue.drain ();
        }

        /**
         * @brief report readiness.
         * @param loop libev loop.
         * @param io io watcher.
         * @param revents libev events.
         */
        static void onIo ([[maybe_unused]] struct ev_loop* loop, ev_io* io, int revents)
        {
            auto* watch = static_cast<Watch*> (io->data);
            Ready events = Ready::None;
            if (revents & (EV_READ | EV_ERROR))
            {
                events |= Ready::Read;
            }
            if (revents & (EV_WRITE | EV_ERROR))
            {
                events |= Ready::Write;
            }
            watch->cb (watch->ctx, events);
        }

        /// event loop.
        struct ev_loop* _loop = nullptr;

        /// cross-thread wakeup watcher.
        ev_async _async{};

        /// posted tasks.
        TaskQueue _queue;

        /// watches.
        std::vector<std::unique_ptr<Watch>> _watches;

        /// loop thread.
        LoopThread _thread;
    };

    /**
     * @brief libev epoll reactor adapter.
     */
    struct LibevEpollAdapter final : LibevReactorBase<LibevEpollAdapter>
    {
        /// library and backend.
        static constexpr const char* name = "libev/epoll";

        /// libev backend.
        static constexpr unsigned backend = EVBACKEND_EPOLL;
    };
}

#endif
