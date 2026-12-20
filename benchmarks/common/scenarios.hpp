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

#ifndef IO_BENCH_SCENARIOS_HPP
#define IO_BENCH_SCENARIOS_HPP

// bench.
#include <common/loop.hpp>
#include <common/net.hpp>

// C++.
#include <type_traits>
#include <algorithm>
#include <cstdint>
#include <cstring>
#include <atomic>
#include <chrono>
#include <memory>
#include <vector>

// C.
#include <sys/types.h>
#include <sys/epoll.h>

namespace bench
{
    /**
     * @brief function posted to the event loop.
     */
    struct TaskBase
    {
        void (*fn) (TaskBase*) = nullptr; /**< function run on the loop. */
        void* ctx = nullptr;              /**< user context. */
    };

    /**
     * @brief post a task, retrying while the adapter queue is full.
     * @param adapter event loop adapter.
     * @param task task to post.
     */
    template <typename Adapter>
    void postRetry (Adapter& adapter, typename Adapter::Task& task)
    {
        while (!adapter.post (task))
        {
            IO_BENCH_PAUSE ();
        }
    }

    /**
     * @brief run a function on the event loop and wait for it to return.
     * @param adapter event loop adapter.
     * @param body function to run.
     */
    template <typename Adapter, typename Body>
    void runOnLoop (Adapter& adapter, Body&& body)
    {
        struct SyncTask : Adapter::Task
        {
            Done done; /**< completion flag. */
        };

        SyncTask task;
        task.ctx = &body;
        task.fn = [] (TaskBase* base) {
            auto* self = static_cast<SyncTask*> (base);
            (*static_cast<std::remove_reference_t<Body>*> (self->ctx)) ();
            self->done.set ();
        };
        postRetry (adapter, task);
        task.done.wait ();
    }

    /**
     * @brief abort on a failed or empty transfer.
     * @param result byte count or negative errno.
     * @param what transfer name.
     */
    inline void checkIo (ssize_t result, const char* what)
    {
        if (result <= 0)
        {
            fatal (what, result < 0 ? static_cast<int> (-result) : EPIPE);
        }
    }

    /**
     * @brief abort on an incomplete transfer.
     * @param result byte count or negative errno.
     * @param expected expected byte count.
     * @param what transfer name.
     */
    inline void checkFull (ssize_t result, size_t expected, const char* what)
    {
        checkIo (result, what);
        if (static_cast<size_t> (result) != expected)
        {
            fatal (what, EMSGSIZE);
        }
    }

    /**
     * @brief convert a syscall result.
     * @param n syscall result.
     * @return byte count or negative errno.
     */
    inline ssize_t syscallResult (ssize_t n) noexcept
    {
        return n == -1 ? -errno : n;
    }

    /**
     * @brief check if a syscall would have blocked.
     * @param n syscall result.
     * @return true if the syscall would have blocked.
     */
    inline bool wouldBlock (ssize_t n) noexcept
    {
        return n == -1 && (errno == EAGAIN || errno == EWOULDBLOCK);
    }

    /**
     * @brief busy-wait until a deadline.
     * @param deadline time to wait for.
     */
    inline void spinUntil (std::chrono::steady_clock::time_point deadline) noexcept
    {
        while (std::chrono::steady_clock::now () < deadline)
        {
            IO_BENCH_PAUSE ();
        }
    }

    /**
     * @brief allocate a filled buffer.
     * @param size buffer size.
     * @param fill fill byte.
     * @return buffer.
     */
    inline std::unique_ptr<char[]> makeBuffer (size_t size, char fill)
    {
        auto buffer = std::make_unique<char[]> (size);
        std::memset (buffer.get (), fill, size);
        return buffer;
    }

    /**
     * @brief ping-pong echo client, driven by the benchmark thread.
     */
    class EchoClient final
    {
    public:
        /**
         * @brief create instance.
         * @param proto transport.
         * @param conns number of connections.
         * @param size message size.
         * @param samples latency samples to reserve.
         */
        EchoClient (Proto proto, int conns, size_t size, size_t samples)
        : _size (size)
        , _message (makeBuffer (size, 'p'))
        , _conns (static_cast<size_t> (conns))
        , _events (static_cast<size_t> (conns))
        , _epoll (epoll_create1 (EPOLL_CLOEXEC))
        {
            if (_epoll == -1)
            {
                fatal ("epoll_create1");
            }
            _latencies.reserve (samples);
            for (Conn& conn : _conns)
            {
                conn.fds = socketPair (proto);
                conn.buf = makeBuffer (size, 0);
                epoll_event ev{};
                ev.events = EPOLLIN;
                ev.data.ptr = &conn;
                if (epoll_ctl (_epoll, EPOLL_CTL_ADD, conn.fds.first, &ev) == -1)
                {
                    fatal ("epoll_ctl");
                }
            }
        }

        /**
         * @brief copy constructor.
         * @param other other object to copy.
         */
        EchoClient (const EchoClient& other) = delete;

        /**
         * @brief copy assignment operator.
         * @param other other object to copy.
         * @return current object.
         */
        EchoClient& operator= (const EchoClient& other) = delete;

        /**
         * @brief move constructor.
         * @param other other object to move.
         */
        EchoClient (EchoClient&& other) = delete;

        /**
         * @brief move assignment operator.
         * @param other other object to move.
         * @return current object.
         */
        EchoClient& operator= (EchoClient&& other) = delete;

        /**
         * @brief destroy instance.
         */
        ~EchoClient ()
        {
            for (Conn& conn : _conns)
            {
                close (conn.fds.first);
            }
            close (_epoll);
        }

        /**
         * @brief get the number of connections.
         * @return number of connections.
         */
        size_t conns () const noexcept
        {
            return _conns.size ();
        }

        /**
         * @brief get the server end of a connection.
         * @param i connection index.
         * @return server socket.
         */
        int server (size_t i) const noexcept
        {
            return _conns[i].fds.second;
        }

        /**
         * @brief run round trips on every connection.
         * @param perConn round trips per connection.
         */
        void run (uint64_t perConn)
        {
            for (Conn& conn : _conns)
            {
                conn.left = perConn;
                send (conn);
            }
            size_t active = _conns.size ();
            while (active)
            {
                int n = epoll_wait (_epoll, _events.data (), static_cast<int> (_events.size ()), 0);
                if (n == -1)
                {
                    fatal ("epoll_wait");
                }
                for (int i = 0; i < n; ++i)
                {
                    Conn& conn = *static_cast<Conn*> (_events[i].data.ptr);
                    ssize_t result = ::recv (conn.fds.first, conn.buf.get () + conn.got, _size - conn.got, 0);
                    if (wouldBlock (result))
                    {
                        continue;
                    }
                    checkIo (syscallResult (result), "client read");
                    conn.got += static_cast<size_t> (result);
                    if (conn.got < _size)
                    {
                        continue;
                    }
                    record (conn);
                    if (--conn.left)
                    {
                        send (conn);
                    }
                    else
                    {
                        --active;
                    }
                }
            }
        }

        /**
         * @brief forget the recorded latencies.
         */
        void clearLatencies () noexcept
        {
            _latencies.clear ();
        }

        /**
         * @brief get the recorded latencies.
         * @return round-trip latencies in nanoseconds.
         */
        std::vector<uint32_t>& latencies () noexcept
        {
            return _latencies;
        }

    private:
        /**
         * @brief client connection.
         */
        struct Conn
        {
            FdPair fds{-1, -1};                         /**< client and server sockets. */
            std::unique_ptr<char[]> buf;                /**< receive buffer. */
            std::chrono::steady_clock::time_point sent; /**< send time. */
            size_t got = 0;                             /**< bytes received. */
            uint64_t left = 0;                          /**< round trips left. */
        };

        /**
         * @brief send a message.
         * @param conn connection.
         */
        void send (Conn& conn)
        {
            conn.got = 0;
            conn.sent = std::chrono::steady_clock::now ();
            checkFull (syscallResult (::send (conn.fds.first, _message.get (), _size, MSG_NOSIGNAL)), _size,
                       "client write");
        }

        /**
         * @brief record a round-trip latency.
         * @param conn connection.
         */
        void record (const Conn& conn)
        {
            if (_latencies.size () == _latencies.capacity ())
            {
                fatal ("latency samples", ENOBUFS);
            }
            auto elapsed = std::chrono::steady_clock::now () - conn.sent;
            _latencies.push_back (
                static_cast<uint32_t> (std::chrono::duration_cast<std::chrono::nanoseconds> (elapsed).count ()));
        }

        /// message size.
        size_t _size;

        /// message sent.
        std::unique_ptr<char[]> _message;

        /// connections.
        std::vector<Conn> _conns;

        /// epoll events.
        std::vector<epoll_event> _events;

        /// epoll descriptor.
        int _epoll;

        /// round-trip latencies in nanoseconds.
        std::vector<uint32_t> _latencies;
    };

    /**
     * @brief post scenario.
     */
    template <typename Adapter>
    class Post final
    {
    public:
        /**
         * @brief create instance.
         * @param burst tasks posted per run.
         */
        explicit Post (size_t burst)
        : _burst (burst)
        , _tasks (std::make_unique<typename Adapter::Task[]> (burst))
        {
            for (size_t i = 0; i < burst; ++i)
            {
                _tasks[i].ctx = this;
                _tasks[i].fn = &Post::onTask;
            }
        }

        /**
         * @brief copy constructor.
         * @param other other object to copy.
         */
        Post (const Post& other) = delete;

        /**
         * @brief copy assignment operator.
         * @param other other object to copy.
         * @return current object.
         */
        Post& operator= (const Post& other) = delete;

        /**
         * @brief move constructor.
         * @param other other object to move.
         */
        Post (Post&& other) = delete;

        /**
         * @brief move assignment operator.
         * @param other other object to move.
         * @return current object.
         */
        Post& operator= (Post&& other) = delete;

        /**
         * @brief destroy instance.
         */
        ~Post () = default;

        /**
         * @brief bind the scenario to an adapter.
         * @param adapter event loop adapter.
         */
        void setup (Adapter& adapter)
        {
            _adapter = &adapter;
        }

        /**
         * @brief post a burst and wait for its last task.
         */
        void run ()
        {
            _count.store (0, std::memory_order_relaxed);
            _done.reset ();
            for (size_t i = 0; i < _burst; ++i)
            {
                postRetry (*_adapter, _tasks[i]);
            }
            _done.wait ();
        }

    private:
        /**
         * @brief count a task.
         * @param base posted task.
         */
        static void onTask (TaskBase* base)
        {
            auto& self = *static_cast<Post*> (base->ctx);
            const size_t count = self._count.load (std::memory_order_relaxed) + 1;
            self._count.store (count, std::memory_order_relaxed);
            if (count == self._burst)
            {
                self._done.set ();
            }
        }

        /// tasks posted per run.
        size_t _burst;

        /// posted tasks.
        std::unique_ptr<typename Adapter::Task[]> _tasks;

        /// event loop adapter.
        Adapter* _adapter = nullptr;

        /// tasks run.
        std::atomic<size_t> _count{0};

        /// completion flag.
        Done _done;
    };
}

#endif
