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
#include <chrono>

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
            Watch* next = nullptr;      /**< next free watch. */
        };

        /**
         * @brief timer.
         */
        struct Timer
        {
            ev_timer timer{};           /**< libev timer. */
            TimerCallback cb = nullptr; /**< expiry callback. */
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
            for (auto& timer : _timers)
            {
                ev_timer_stop (_loop, &timer->timer);
            }
            _timers.clear ();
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
            Watch* watch = _free;
            if (watch != nullptr)
            {
                _free = watch->next;
            }
            else
            {
                _watches.push_back (std::make_unique<Watch> ());
                watch = _watches.back ().get ();
            }
            watch->fd = fd;
            watch->cb = cb;
            watch->ctx = ctx;
            ev_io_init (&watch->io, &LibevReactorBase::onIo, fd, 0);
            watch->io.data = watch;
            want (watch, read, write);
            return watch;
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

        /**
         * @brief stop watching a descriptor, closed by the scenario afterwards.
         * @param watch watch.
         */
        void unwatch (Watch* watch)
        {
            want (watch, false, false);
            watch->next = _free;
            _free = watch;
        }

        /**
         * @brief create a timer.
         * @param cb expiry callback.
         * @param ctx callback context.
         * @return timer.
         */
        Timer* timer (TimerCallback cb, void* ctx)
        {
            auto timer = std::make_unique<Timer> ();
            timer->cb = cb;
            timer->ctx = ctx;
            ev_init (&timer->timer, &LibevReactorBase::onTimer);
            timer->timer.data = timer.get ();
            _timers.push_back (std::move (timer));
            return _timers.back ().get ();
        }

        /**
         * @brief arm a timer, replacing its pending expiry.
         * @param timer timer.
         * @param delay delay before expiry.
         */
        void arm (Timer* timer, std::chrono::nanoseconds delay)
        {
            timer->timer.repeat = std::chrono::duration<ev_tstamp> (delay).count ();
            ev_timer_again (_loop, &timer->timer);
        }

        /**
         * @brief cancel a timer.
         * @param timer timer.
         */
        void cancel (Timer* timer)
        {
            ev_timer_stop (_loop, &timer->timer);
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
         * @brief report a timer expiry.
         * @param loop libev loop.
         * @param w timer watcher.
         * @param revents libev events.
         */
        static void onTimer (struct ev_loop* loop, ev_timer* w, [[maybe_unused]] int revents)
        {
            auto* timer = static_cast<Timer*> (w->data);
            ev_timer_stop (loop, w);
            timer->cb (timer->ctx);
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

        /// free watches.
        Watch* _free = nullptr;

        /// timers.
        std::vector<std::unique_ptr<Timer>> _timers;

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
