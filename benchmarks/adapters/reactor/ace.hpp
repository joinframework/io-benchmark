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

#ifndef IO_BENCH_ADAPTERS_REACTOR_ACE_HPP
#define IO_BENCH_ADAPTERS_REACTOR_ACE_HPP

// bench.
#include <common/reactor_scenarios.hpp>

// Libraries.
#include <ace/Dev_Poll_Reactor.h>
#include <ace/Event_Handler.h>
#include <ace/Time_Value.h>
#include <ace/Init_ACE.h>
#include <ace/Reactor.h>
#include <ace/Thread.h>

// C++.
#include <memory>
#include <vector>
#include <chrono>

namespace bench
{
    /**
     * @brief ACE process initialization.
     */
    struct AceInit
    {
        /**
         * @brief create instance.
         */
        AceInit ()
        {
            static const int initialized = ACE::init ();
            static_cast<void> (initialized);
        }
    };

    /**
     * @brief ACE reactor adapter.
     */
    class AceReactorAdapter final
    {
    public:
        /// library and backend.
        static constexpr const char* name = "ace/epoll";

        /**
         * @brief posted task.
         */
        struct Task : TaskBase, ACE_Event_Handler
        {
            /**
             * @brief run the task.
             * @param handle notified handle.
             * @return 0.
             */
            int handle_exception ([[maybe_unused]] ACE_HANDLE handle) override
            {
                fn (this);
                return 0;
            }
        };

        /**
         * @brief watched descriptor.
         */
        struct Watch : ACE_Event_Handler
        {
            ACE_HANDLE fd = ACE_INVALID_HANDLE;                   /**< watched descriptor. */
            ReadyCallback cb = nullptr;                           /**< readiness callback. */
            void* ctx = nullptr;                                  /**< callback context. */
            ACE_Reactor_Mask mask = ACE_Event_Handler::NULL_MASK; /**< watched ACE events. */
            Watch* next = nullptr;                                /**< next free watch. */

            /**
             * @brief get the watched descriptor.
             * @return watched descriptor.
             */
            ACE_HANDLE get_handle () const override
            {
                return fd;
            }

            /**
             * @brief report readability.
             * @param handle ready handle.
             * @return 0.
             */
            int handle_input ([[maybe_unused]] ACE_HANDLE handle) override
            {
                cb (ctx, Ready::Read);
                return 0;
            }

            /**
             * @brief report writability.
             * @param handle ready handle.
             * @return 0.
             */
            int handle_output ([[maybe_unused]] ACE_HANDLE handle) override
            {
                cb (ctx, Ready::Write);
                return 0;
            }
        };

        /**
         * @brief timer.
         */
        struct Timer : ACE_Event_Handler
        {
            long id = -1;               /**< timer queue identifier. */
            TimerCallback cb = nullptr; /**< expiry callback. */
            void* ctx = nullptr;        /**< callback context. */

            /**
             * @brief report an expiry.
             * @param now expiry time.
             * @param act asynchronous completion token.
             * @return 0.
             */
            int handle_timeout ([[maybe_unused]] const ACE_Time_Value& now, [[maybe_unused]] const void* act) override
            {
                id = -1;
                cb (ctx);
                return 0;
            }
        };

        /**
         * @brief create instance.
         */
        AceReactorAdapter ()
        : _reactor (&_impl)
        {
            _thread.start ([this] {
                _reactor.owner (ACE_Thread::self ());
                _reactor.run_reactor_event_loop ();
            });
        }

        /**
         * @brief copy constructor.
         * @param other other object to copy.
         */
        AceReactorAdapter (const AceReactorAdapter& other) = delete;

        /**
         * @brief copy assignment operator.
         * @param other other object to copy.
         * @return current object.
         */
        AceReactorAdapter& operator= (const AceReactorAdapter& other) = delete;

        /**
         * @brief move constructor.
         * @param other other object to move.
         */
        AceReactorAdapter (AceReactorAdapter&& other) = delete;

        /**
         * @brief move assignment operator.
         * @param other other object to move.
         * @return current object.
         */
        AceReactorAdapter& operator= (AceReactorAdapter&& other) = delete;

        /**
         * @brief destroy instance.
         */
        ~AceReactorAdapter ()
        {
            _reactor.end_reactor_event_loop ();
            _thread.join ();
            for (auto& watch : _watches)
            {
                if (watch->mask != ACE_Event_Handler::NULL_MASK)
                {
                    _reactor.remove_handler (watch->fd,
                                             ACE_Event_Handler::ALL_EVENTS_MASK | ACE_Event_Handler::DONT_CALL);
                }
            }
            _watches.clear ();
            for (auto& timer : _timers)
            {
                cancel (timer.get ());
            }
            _timers.clear ();
            _reactor.close ();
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
            return _reactor.notify (&task, ACE_Event_Handler::EXCEPT_MASK) == 0;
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
            ACE_Reactor_Mask mask = ACE_Event_Handler::NULL_MASK;
            if (read)
            {
                mask |= ACE_Event_Handler::READ_MASK;
            }
            if (write)
            {
                mask |= ACE_Event_Handler::WRITE_MASK;
            }
            if (mask == watch->mask)
            {
                return;
            }
            int err = 0;
            if (watch->mask == ACE_Event_Handler::NULL_MASK)
            {
                err = _reactor.register_handler (watch->fd, watch, mask);
            }
            else if (mask == ACE_Event_Handler::NULL_MASK)
            {
                err = _reactor.remove_handler (watch->fd,
                                               ACE_Event_Handler::ALL_EVENTS_MASK | ACE_Event_Handler::DONT_CALL);
            }
            else
            {
                err = _reactor.mask_ops (watch->fd, mask, ACE_Reactor::SET_MASK);
            }
            if (err == -1)
            {
                fatal ("ace reactor");
            }
            watch->mask = mask;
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
            cancel (timer);
            const auto sec = std::chrono::duration_cast<std::chrono::seconds> (delay);
            const auto usec = std::chrono::duration_cast<std::chrono::microseconds> (delay - sec);
            timer->id = _reactor.schedule_timer (
                timer, nullptr,
                ACE_Time_Value (static_cast<time_t> (sec.count ()), static_cast<suseconds_t> (usec.count ())));
            if (timer->id == -1)
            {
                fatal ("ace schedule_timer");
            }
        }

        /**
         * @brief cancel a timer.
         * @param timer timer.
         */
        void cancel (Timer* timer)
        {
            if (timer->id != -1)
            {
                _reactor.cancel_timer (timer->id, nullptr, 1);
                timer->id = -1;
            }
        }

    private:
        /// ACE process initialization.
        AceInit _init;

        /// epoll reactor implementation.
        ACE_Dev_Poll_Reactor _impl;

        /// event loop.
        ACE_Reactor _reactor;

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
