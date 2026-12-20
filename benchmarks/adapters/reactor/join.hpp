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

#ifndef IO_BENCH_ADAPTERS_REACTOR_JOIN_HPP
#define IO_BENCH_ADAPTERS_REACTOR_JOIN_HPP

// bench.
#include <common/reactor_scenarios.hpp>

// Libraries.
#include <join/reactor.hpp>
#include <join/clock.hpp>

// C++.
#include <memory>
#include <vector>

// C.
#include <sys/epoll.h>

namespace bench
{
    /**
     * @brief Join reactor adapter.
     */
    class JoinReactorAdapter final
    {
    public:
        /// library and backend.
        static constexpr const char* name = "join/epoll";

        /**
         * @brief posted task.
         */
        struct Task : TaskBase
        {
            join::Reactor::InvokeHandler handler; /**< bound invoke handler. */
            bool bound = false;                   /**< handler bound. */
        };

        /**
         * @brief watched descriptor.
         */
        struct Watch : join::EventHandler
        {
            int fd = -1;                /**< watched descriptor. */
            ReadyCallback cb = nullptr; /**< readiness callback. */
            void* ctx = nullptr;        /**< callback context. */

        protected:
            /**
             * @brief report readiness.
             * @param descriptor ready descriptor.
             * @param revents epoll events.
             */
            void onEvent ([[maybe_unused]] int descriptor, uint32_t revents) override
            {
                Ready events = Ready::None;
                if (revents & (EPOLLIN | EPOLLRDHUP | EPOLLHUP | EPOLLERR))
                {
                    events |= Ready::Read;
                }
                if (revents & (EPOLLOUT | EPOLLHUP | EPOLLERR))
                {
                    events |= Ready::Write;
                }
                cb (ctx, events);
            }
        };

        /**
         * @brief create instance.
         */
        JoinReactorAdapter ()
        {
            join::Rdtsc::calibrate ();
            _thread.start ([this] {
                _reactor.run ();
            });
            while (!_reactor.isRunning ())
            {
                IO_BENCH_PAUSE ();
            }
        }

        /**
         * @brief copy constructor.
         * @param other other object to copy.
         */
        JoinReactorAdapter (const JoinReactorAdapter& other) = delete;

        /**
         * @brief copy assignment operator.
         * @param other other object to copy.
         * @return current object.
         */
        JoinReactorAdapter& operator= (const JoinReactorAdapter& other) = delete;

        /**
         * @brief move constructor.
         * @param other other object to move.
         */
        JoinReactorAdapter (JoinReactorAdapter&& other) = delete;

        /**
         * @brief move assignment operator.
         * @param other other object to move.
         * @return current object.
         */
        JoinReactorAdapter& operator= (JoinReactorAdapter&& other) = delete;

        /**
         * @brief destroy instance.
         */
        ~JoinReactorAdapter ()
        {
            _reactor.stop ();
            _thread.join ();
            _watches.clear ();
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
                task.handler = [&task] () {
                    task.fn (&task);
                    return 0;
                };
                task.bound = true;
            }
            return _reactor.invoke (&task.handler, false) == 0;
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
            const uint32_t events = (read ? EPOLLIN | EPOLLRDHUP : 0u) | (write ? EPOLLOUT : 0u);
            int err = 0;
            if (read || write)
            {
                err = _reactor.addHandler (watch->fd, watch, events);
            }
            else
            {
                err = unwatch (_reactor, watch);
            }
            if (err == -1 && (read || write))
            {
                fatal ("join reactor", join::lastError.value ());
            }
        }

    private:
        /**
         * @brief stop watching a descriptor.
         * @param reactor reactor.
         * @param handler event handler.
         * @return 0 on success, -1 on failure.
         */
        template <typename Reactor, typename Handler>
        static int unwatch (Reactor& reactor, Handler* handler)
        {
            if constexpr (requires { reactor.delHandler (handler); })
            {
                return reactor.delHandler (handler);
            }
            else
            {
                return reactor.delHandler (handler->fd);
            }
        }

        /// event loop.
        join::Reactor _reactor;

        /// watches.
        std::vector<std::unique_ptr<Watch>> _watches;

        /// loop thread.
        LoopThread _thread;
    };
}

#endif
