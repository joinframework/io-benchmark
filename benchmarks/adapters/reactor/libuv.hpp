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

#ifndef IO_BENCH_ADAPTERS_REACTOR_LIBUV_HPP
#define IO_BENCH_ADAPTERS_REACTOR_LIBUV_HPP

// bench.
#include <common/reactor_scenarios.hpp>
#include <common/task_queue.hpp>

// Libraries.
#include <uv.h>

// C++.
#include <cstdint>
#include <memory>
#include <vector>
#include <chrono>

namespace bench
{
    /**
     * @brief libuv reactor adapter.
     */
    class LibuvReactorAdapter final
    {
    public:
        /// library and backend.
        static constexpr const char* name = "libuv/epoll";

        /// finest timer delay: libuv timers take milliseconds.
        static constexpr std::chrono::nanoseconds timerResolution = std::chrono::milliseconds (1);

        /// posted task.
        using Task = QueuedTask;

        /**
         * @brief watched descriptor.
         */
        struct Watch
        {
            uv_poll_t poll{};                     /**< libuv poll handle. */
            int events = 0;                       /**< watched libuv events. */
            ReadyCallback cb = nullptr;           /**< readiness callback. */
            void* ctx = nullptr;                  /**< callback context. */
            LibuvReactorAdapter* owner = nullptr; /**< owning adapter. */
            Watch* next = nullptr;                /**< next free watch. */
        };

        /**
         * @brief timer.
         */
        struct Timer
        {
            uv_timer_t timer{};         /**< libuv timer handle. */
            TimerCallback cb = nullptr; /**< expiry callback. */
            void* ctx = nullptr;        /**< callback context. */
        };

        /**
         * @brief create instance.
         */
        LibuvReactorAdapter ()
        {
            check (uv_loop_init (&_loop), "uv_loop_init");
            check (uv_async_init (&_loop, &_async, &LibuvReactorAdapter::onAsync), "uv_async_init");
            _async.data = this;

            _thread.start ([this] {
                uv_run (&_loop, UV_RUN_DEFAULT);
            });
        }

        /**
         * @brief copy constructor.
         * @param other other object to copy.
         */
        LibuvReactorAdapter (const LibuvReactorAdapter& other) = delete;

        /**
         * @brief copy assignment operator.
         * @param other other object to copy.
         * @return current object.
         */
        LibuvReactorAdapter& operator= (const LibuvReactorAdapter& other) = delete;

        /**
         * @brief move constructor.
         * @param other other object to move.
         */
        LibuvReactorAdapter (LibuvReactorAdapter&& other) = delete;

        /**
         * @brief move assignment operator.
         * @param other other object to move.
         * @return current object.
         */
        LibuvReactorAdapter& operator= (LibuvReactorAdapter&& other) = delete;

        /**
         * @brief destroy instance.
         */
        ~LibuvReactorAdapter ()
        {
            Task stop;
            stop.ctx = this;
            stop.fn = [] (TaskBase* base) {
                auto* self = static_cast<LibuvReactorAdapter*> (base->ctx);
                self->_stopping = true;
                uv_walk (
                    &self->_loop,
                    [] (uv_handle_t* handle, void*) {
                        if (!uv_is_closing (handle))
                        {
                            uv_close (handle, nullptr);
                        }
                    },
                    nullptr);
            };
            post (stop);
            _thread.join ();
            _watches.clear ();
            _timers.clear ();
            uv_loop_close (&_loop);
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
            uv_async_send (&_async);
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
            watch->cb = cb;
            watch->ctx = ctx;
            watch->owner = this;
            watch->events = 0;
            check (uv_poll_init_socket (&_loop, &watch->poll, fd), "uv_poll_init_socket");
            watch->poll.data = watch;
            want (watch, read, write);
            return watch;
        }

        /**
         * @brief stop watching a descriptor, closed by the scenario afterwards.
         * @param watch watch.
         */
        void unwatch (Watch* watch)
        {
            uv_close (reinterpret_cast<uv_handle_t*> (&watch->poll), &LibuvReactorAdapter::onClosed);
        }

        /**
         * @brief change the watched events.
         * @param watch watch.
         * @param read watch for reading.
         * @param write watch for writing.
         */
        void want (Watch* watch, bool read, bool write)
        {
            const int events = (read ? UV_READABLE : 0) | (write ? UV_WRITABLE : 0);
            if (events == watch->events)
            {
                return;
            }
            if (events != 0)
            {
                check (uv_poll_start (&watch->poll, events, &LibuvReactorAdapter::onPoll), "uv_poll_start");
            }
            else
            {
                check (uv_poll_stop (&watch->poll), "uv_poll_stop");
            }
            watch->events = events;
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
            check (uv_timer_init (&_loop, &timer->timer), "uv_timer_init");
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
            const auto ms = std::chrono::ceil<std::chrono::milliseconds> (delay);
            check (
                uv_timer_start (&timer->timer, &LibuvReactorAdapter::onTimer, static_cast<uint64_t> (ms.count ()), 0),
                "uv_timer_start");
        }

        /**
         * @brief cancel a timer.
         * @param timer timer.
         */
        void cancel (Timer* timer)
        {
            check (uv_timer_stop (&timer->timer), "uv_timer_stop");
        }

    private:
        /**
         * @brief abort on a libuv error.
         * @param result libuv result.
         * @param what libuv call.
         */
        static void check (int result, const char* what)
        {
            if (result < 0)
            {
                fatal (what, -result);
            }
        }

        /**
         * @brief recycle a closed watch.
         * @param handle poll handle.
         */
        static void onClosed (uv_handle_t* handle)
        {
            auto* watch = static_cast<Watch*> (handle->data);
            watch->next = watch->owner->_free;
            watch->owner->_free = watch;
        }

        /**
         * @brief report a timer expiry.
         * @param handle timer handle.
         */
        static void onTimer (uv_timer_t* handle)
        {
            auto* timer = static_cast<Timer*> (handle->data);
            timer->cb (timer->ctx);
        }

        /**
         * @brief drain the task queue.
         * @param handle async handle.
         */
        static void onAsync (uv_async_t* handle)
        {
            static_cast<LibuvReactorAdapter*> (handle->data)->_queue.drain ();
        }

        /**
         * @brief report readiness.
         * @param handle poll handle.
         * @param status libuv status.
         * @param revents libuv events.
         */
        static void onPoll (uv_poll_t* handle, int status, int revents)
        {
            auto* watch = static_cast<Watch*> (handle->data);
            if (watch->owner->_stopping)
            {
                return;
            }
            Ready events = Ready::None;
            if ((status < 0) || (revents & (UV_READABLE | UV_DISCONNECT)))
            {
                events |= Ready::Read;
            }
            if ((status < 0) || (revents & UV_WRITABLE))
            {
                events |= Ready::Write;
            }
            watch->cb (watch->ctx, events);
        }

        /// event loop.
        uv_loop_t _loop{};

        /// cross-thread wakeup handle.
        uv_async_t _async{};

        /// posted tasks.
        TaskQueue _queue;

        /// loop stopping.
        bool _stopping = false;

        /// watches.
        std::vector<std::unique_ptr<Watch>> _watches;

        /// free watches.
        Watch* _free = nullptr;

        /// timers.
        std::vector<std::unique_ptr<Timer>> _timers;

        /// loop thread.
        LoopThread _thread;
    };
}

#endif
