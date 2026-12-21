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

#ifndef IO_BENCH_ADAPTERS_REACTOR_LIBEVENT_HPP
#define IO_BENCH_ADAPTERS_REACTOR_LIBEVENT_HPP

// bench.
#include <common/reactor_scenarios.hpp>

// Libraries.
#include <event2/event_struct.h>
#include <event2/thread.h>
#include <event2/event.h>

// C++.
#include <cstring>
#include <memory>
#include <vector>
#include <cerrno>
#include <chrono>

// C.
#include <sys/time.h>

namespace bench
{
    /**
     * @brief libevent reactor adapter base.
     */
    template <typename Derived>
    class LibeventReactorBase
    {
    public:
        /**
         * @brief posted task.
         */
        struct Task : TaskBase
        {
            event ev{};         /**< activated event. */
            bool bound = false; /**< event assigned. */
        };

        /**
         * @brief watched descriptor.
         */
        struct Watch
        {
            event* ev = nullptr;        /**< persistent event. */
            int fd = -1;                /**< watched descriptor. */
            short events = 0;           /**< watched libevent events. */
            ReadyCallback cb = nullptr; /**< readiness callback. */
            void* ctx = nullptr;        /**< callback context. */
            Watch* next = nullptr;      /**< next free watch. */
        };

        /**
         * @brief timer.
         */
        struct Timer
        {
            event ev{};                 /**< timer event. */
            TimerCallback cb = nullptr; /**< expiry callback. */
            void* ctx = nullptr;        /**< callback context. */
        };

        /**
         * @brief create instance.
         */
        LibeventReactorBase ()
        {
            static const int threads = evthread_use_pthreads ();
            if (threads != 0)
            {
                fatal ("evthread_use_pthreads", ENOSYS);
            }

            event_config* config = event_config_new ();
            for (const char* method : {"epoll", "poll", "select"})
            {
                if (std::strcmp (method, Derived::method) != 0)
                {
                    event_config_avoid_method (config, method);
                }
            }
            _base = event_base_new_with_config (config);
            event_config_free (config);
            if (!_base || std::strcmp (event_base_get_method (_base), Derived::method) != 0)
            {
                fatal ("event_base_new_with_config", ENOTSUP);
            }

            _thread.start ([this] {
                event_base_loop (_base, EVLOOP_NO_EXIT_ON_EMPTY);
            });
        }

        /**
         * @brief copy constructor.
         * @param other other object to copy.
         */
        LibeventReactorBase (const LibeventReactorBase& other) = delete;

        /**
         * @brief copy assignment operator.
         * @param other other object to copy.
         * @return current object.
         */
        LibeventReactorBase& operator= (const LibeventReactorBase& other) = delete;

        /**
         * @brief move constructor.
         * @param other other object to move.
         */
        LibeventReactorBase (LibeventReactorBase&& other) = delete;

        /**
         * @brief move assignment operator.
         * @param other other object to move.
         * @return current object.
         */
        LibeventReactorBase& operator= (LibeventReactorBase&& other) = delete;

        /**
         * @brief destroy instance.
         */
        ~LibeventReactorBase ()
        {
            event_base_loopbreak (_base);
            _thread.join ();
            for (auto& watch : _watches)
            {
                event_free (watch->ev);
            }
            _watches.clear ();
            for (auto& timer : _timers)
            {
                event_del (&timer->ev);
            }
            _timers.clear ();
            event_base_free (_base);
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
            if (!task.bound)
            {
                event_assign (&task.ev, _base, -1, 0, &LibeventReactorBase::onTask, &task);
                task.bound = true;
            }
            event_active (&task.ev, EV_TIMEOUT, 1);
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
                watch->ev = event_new (_base, fd, EV_PERSIST, &LibeventReactorBase::onEvent, watch);
            }
            watch->fd = fd;
            watch->cb = cb;
            watch->ctx = ctx;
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
            const short events = static_cast<short> ((read ? EV_READ : 0) | (write ? EV_WRITE : 0));
            if (events == watch->events)
            {
                return;
            }
            event_del (watch->ev);
            if (events != 0)
            {
                event_assign (watch->ev, _base, watch->fd, events | EV_PERSIST, &LibeventReactorBase::onEvent, watch);
                event_add (watch->ev, nullptr);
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
            event_assign (&timer->ev, _base, -1, 0, &LibeventReactorBase::onTimer, timer.get ());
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
            const auto sec = std::chrono::duration_cast<std::chrono::seconds> (delay);
            timeval tv{};
            tv.tv_sec = static_cast<time_t> (sec.count ());
            tv.tv_usec =
                static_cast<suseconds_t> (std::chrono::duration_cast<std::chrono::microseconds> (delay - sec).count ());
            if (event_add (&timer->ev, &tv) == -1)
            {
                fatal ("event_add", EINVAL);
            }
        }

        /**
         * @brief cancel a timer.
         * @param timer timer.
         */
        void cancel (Timer* timer)
        {
            event_del (&timer->ev);
        }

    private:
        /**
         * @brief report a timer expiry.
         * @param fd descriptor.
         * @param what libevent events.
         * @param arg timer.
         */
        static void onTimer ([[maybe_unused]] evutil_socket_t fd, [[maybe_unused]] short what, void* arg)
        {
            auto* timer = static_cast<Timer*> (arg);
            timer->cb (timer->ctx);
        }

        /**
         * @brief run a posted task.
         * @param fd descriptor.
         * @param what libevent events.
         * @param arg task.
         */
        static void onTask ([[maybe_unused]] evutil_socket_t fd, [[maybe_unused]] short what, void* arg)
        {
            auto* task = static_cast<Task*> (arg);
            task->fn (task);
        }

        /**
         * @brief report readiness.
         * @param fd descriptor.
         * @param what libevent events.
         * @param arg watch.
         */
        static void onEvent ([[maybe_unused]] evutil_socket_t fd, short what, void* arg)
        {
            auto* watch = static_cast<Watch*> (arg);
            Ready events = Ready::None;
            if (what & EV_READ)
            {
                events |= Ready::Read;
            }
            if (what & EV_WRITE)
            {
                events |= Ready::Write;
            }
            watch->cb (watch->ctx, events);
        }

        /// event loop.
        event_base* _base = nullptr;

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
     * @brief libevent epoll reactor adapter.
     */
    struct LibeventEpollAdapter final : LibeventReactorBase<LibeventEpollAdapter>
    {
        /// library and backend.
        static constexpr const char* name = "libevent/epoll";

        /// libevent method.
        static constexpr const char* method = "epoll";
    };
}

#endif
