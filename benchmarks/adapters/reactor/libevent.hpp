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
            auto watch = std::make_unique<Watch> ();
            watch->fd = fd;
            watch->cb = cb;
            watch->ctx = ctx;
            watch->ev = event_new (_base, fd, EV_PERSIST, &LibeventReactorBase::onEvent, watch.get ());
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

    private:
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
