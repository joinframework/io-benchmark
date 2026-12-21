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
#include <cerrno>
#include <chrono>
#include <memory>
#include <thread>
#include <vector>
#include <array>

// C.
#include <netinet/in.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <sys/epoll.h>
#include <sys/prctl.h>
#include <unistd.h>
#include <time.h>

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

    /// timer expiry notification.
    using TimerCallback = void (*) (void* ctx);

    /**
     * @brief finest timer delay an adapter can express.
     */
    template <typename Adapter>
    inline constexpr std::chrono::nanoseconds timer_resolution_v = std::chrono::nanoseconds (1);

    /**
     * @brief finest timer delay an adapter can express.
     */
    template <typename Adapter>
        requires requires { Adapter::timerResolution; }
    inline constexpr std::chrono::nanoseconds timer_resolution_v<Adapter> = Adapter::timerResolution;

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
     * @brief short-lived connection client.
     */
    class ChurnClient final
    {
    public:
        /**
         * @brief create instance.
         * @param server listening address.
         * @param conns connections in flight.
         * @param size message size.
         * @param samples latency samples to reserve.
         */
        ChurnClient (const sockaddr_in& server, int conns, size_t size, size_t samples)
        : _server (server)
        , _size (size)
        , _message (makeBuffer (size, 'c'))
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
                conn.buf = makeBuffer (size + 1, 0);
            }
        }

        /**
         * @brief copy constructor.
         * @param other other object to copy.
         */
        ChurnClient (const ChurnClient& other) = delete;

        /**
         * @brief copy assignment operator.
         * @param other other object to copy.
         * @return current object.
         */
        ChurnClient& operator= (const ChurnClient& other) = delete;

        /**
         * @brief move constructor.
         * @param other other object to move.
         */
        ChurnClient (ChurnClient&& other) = delete;

        /**
         * @brief move assignment operator.
         * @param other other object to move.
         * @return current object.
         */
        ChurnClient& operator= (ChurnClient&& other) = delete;

        /**
         * @brief destroy instance.
         */
        ~ChurnClient ()
        {
            close (_epoll);
        }

        /**
         * @brief get the number of connections in flight.
         * @return number of connections in flight.
         */
        size_t conns () const noexcept
        {
            return _conns.size ();
        }

        /**
         * @brief open, echo and close connections until each slot has done its share.
         * @param perConn connections per slot.
         */
        void run (uint64_t perConn)
        {
            for (Conn& conn : _conns)
            {
                conn.left = perConn;
                open (conn);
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
                    ssize_t result = ::recv (conn.fd, conn.buf.get () + conn.got, _size + 1 - conn.got, MSG_DONTWAIT);
                    if (wouldBlock (result))
                    {
                        continue;
                    }
                    if (result != 0)
                    {
                        checkIo (syscallResult (result), "client read");
                        conn.got += static_cast<size_t> (result);
                        if (conn.got > _size)
                        {
                            fatal ("client read", EMSGSIZE);
                        }
                        continue;
                    }
                    if (conn.got != _size)
                    {
                        fatal ("client read", EPIPE);
                    }
                    close (conn.fd);
                    record (conn);
                    if (--conn.left)
                    {
                        open (conn);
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
         * @return connection latencies in nanoseconds.
         */
        std::vector<uint32_t>& latencies () noexcept
        {
            return _latencies;
        }

    private:
        /**
         * @brief client connection slot.
         */
        struct Conn
        {
            int fd = -1;                                 /**< client socket. */
            std::unique_ptr<char[]> buf;                 /**< receive buffer. */
            std::chrono::steady_clock::time_point start; /**< connect time. */
            size_t got = 0;                              /**< bytes received. */
            uint64_t left = 0;                           /**< connections left. */
        };

        /**
         * @brief connect a slot and send its message.
         * @param conn connection slot.
         */
        void open (Conn& conn)
        {
            conn.got = 0;
            conn.start = std::chrono::steady_clock::now ();
            conn.fd = ::socket (AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
            if (conn.fd == -1)
            {
                fatal ("socket");
            }
            if (::connect (conn.fd, reinterpret_cast<const sockaddr*> (&_server), sizeof (_server)) == -1)
            {
                fatal ("connect");
            }
            checkFull (syscallResult (::send (conn.fd, _message.get (), _size, MSG_NOSIGNAL)), _size, "client write");
            epoll_event ev{};
            ev.events = EPOLLIN;
            ev.data.ptr = &conn;
            if (epoll_ctl (_epoll, EPOLL_CTL_ADD, conn.fd, &ev) == -1)
            {
                fatal ("epoll_ctl");
            }
        }

        /**
         * @brief record the latency of a connection.
         * @param conn connection slot.
         */
        void record (const Conn& conn)
        {
            if (_latencies.size () == _latencies.capacity ())
            {
                fatal ("latency samples", ENOBUFS);
            }
            auto elapsed = std::chrono::steady_clock::now () - conn.start;
            _latencies.push_back (
                static_cast<uint32_t> (std::chrono::duration_cast<std::chrono::nanoseconds> (elapsed).count ()));
        }

        /// listening address.
        sockaddr_in _server;

        /// message size.
        size_t _size;

        /// message sent.
        std::unique_ptr<char[]> _message;

        /// connection slots.
        std::vector<Conn> _conns;

        /// epoll events.
        std::vector<epoll_event> _events;

        /// epoll descriptor.
        int _epoll;

        /// connection latencies in nanoseconds.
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

    /**
     * @brief timer delay scenario.
     */
    template <typename Adapter>
    class TimerDelay final
    {
    public:
        /**
         * @brief create instance.
         * @param delay timer delay.
         * @param samples delay samples to reserve.
         */
        TimerDelay (std::chrono::nanoseconds delay, size_t samples)
        : _delay (delay)
        {
            _samples.reserve (samples);
            _start.ctx = this;
            _start.fn = [] (TaskBase* base) {
                static_cast<TimerDelay*> (base->ctx)->start ();
            };
        }

        /**
         * @brief copy constructor.
         * @param other other object to copy.
         */
        TimerDelay (const TimerDelay& other) = delete;

        /**
         * @brief copy assignment operator.
         * @param other other object to copy.
         * @return current object.
         */
        TimerDelay& operator= (const TimerDelay& other) = delete;

        /**
         * @brief move constructor.
         * @param other other object to move.
         */
        TimerDelay (TimerDelay&& other) = delete;

        /**
         * @brief move assignment operator.
         * @param other other object to move.
         * @return current object.
         */
        TimerDelay& operator= (TimerDelay&& other) = delete;

        /**
         * @brief destroy instance.
         */
        ~TimerDelay () = default;

        /**
         * @brief create the timer.
         * @param adapter event loop adapter.
         */
        void setup (Adapter& adapter)
        {
            _adapter = &adapter;
            runOnLoop (adapter, [this] {
                _timer = _adapter->timer (&TimerDelay::onExpire, this);
            });
        }

        /**
         * @brief arm the timer from the loop and wait for it to expire.
         */
        void run ()
        {
            _done.reset ();
            postRetry (*_adapter, _start);
            _done.wait ();
        }

        /**
         * @brief forget the recorded delays.
         */
        void clearSamples () noexcept
        {
            _samples.clear ();
        }

        /**
         * @brief get the recorded delays.
         * @return delays from arming to expiry in nanoseconds.
         */
        std::vector<uint32_t>& samples () noexcept
        {
            return _samples;
        }

    private:
        /**
         * @brief arm the timer.
         */
        void start ()
        {
            _armed = std::chrono::steady_clock::now ();
            _adapter->arm (_timer, _delay);
        }

        /**
         * @brief record the delay of an expiry.
         * @param ctx scenario.
         */
        static void onExpire (void* ctx)
        {
            auto& self = *static_cast<TimerDelay*> (ctx);
            if (self._samples.size () == self._samples.capacity ())
            {
                fatal ("timer samples", ENOBUFS);
            }
            auto elapsed = std::chrono::steady_clock::now () - self._armed;
            self._samples.push_back (
                static_cast<uint32_t> (std::chrono::duration_cast<std::chrono::nanoseconds> (elapsed).count ()));
            self._done.set ();
        }

        /// timer delay.
        std::chrono::nanoseconds _delay;

        /// arming task.
        typename Adapter::Task _start;

        /// event loop adapter.
        Adapter* _adapter = nullptr;

        /// timer.
        typename Adapter::Timer* _timer = nullptr;

        /// arming time.
        std::chrono::steady_clock::time_point _armed;

        /// delays from arming to expiry in nanoseconds.
        std::vector<uint32_t> _samples;

        /// completion flag.
        Done _done;
    };

    /**
     * @brief timer cancellation scenario.
     */
    template <typename Adapter>
    class TimerCancel final
    {
    public:
        /**
         * @brief create instance.
         * @param count timers armed and cancelled per round.
         * @param rounds rounds per run.
         */
        TimerCancel (size_t count, size_t rounds)
        : _timers (count)
        , _rounds (rounds)
        {
            _start.ctx = this;
            _start.fn = [] (TaskBase* base) {
                static_cast<TimerCancel*> (base->ctx)->churn ();
            };
        }

        /**
         * @brief copy constructor.
         * @param other other object to copy.
         */
        TimerCancel (const TimerCancel& other) = delete;

        /**
         * @brief copy assignment operator.
         * @param other other object to copy.
         * @return current object.
         */
        TimerCancel& operator= (const TimerCancel& other) = delete;

        /**
         * @brief move constructor.
         * @param other other object to move.
         */
        TimerCancel (TimerCancel&& other) = delete;

        /**
         * @brief move assignment operator.
         * @param other other object to move.
         * @return current object.
         */
        TimerCancel& operator= (TimerCancel&& other) = delete;

        /**
         * @brief destroy instance.
         */
        ~TimerCancel () = default;

        /**
         * @brief create the timers.
         * @param adapter event loop adapter.
         */
        void setup (Adapter& adapter)
        {
            _adapter = &adapter;
            runOnLoop (adapter, [this] {
                for (auto& timer : _timers)
                {
                    timer = _adapter->timer (&TimerCancel::onExpire, this);
                }
            });
        }

        /**
         * @brief arm and cancel every timer from the loop.
         */
        void run ()
        {
            _done.reset ();
            postRetry (*_adapter, _start);
            _done.wait ();
        }

    private:
        /**
         * @brief arm every timer, then cancel them, round after round.
         */
        void churn ()
        {
            for (size_t round = 0; round < _rounds; ++round)
            {
                for (auto* timer : _timers)
                {
                    _adapter->arm (timer, _timeout);
                }
                for (auto* timer : _timers)
                {
                    _adapter->cancel (timer);
                }
            }
            _done.set ();
        }

        /**
         * @brief abort on an expiry.
         * @param ctx scenario.
         */
        static void onExpire ([[maybe_unused]] void* ctx)
        {
            fatal ("timer expired", ETIMEDOUT);
        }

        /// delay of the armed timers.
        static constexpr std::chrono::seconds _timeout{30};

        /// timers.
        std::vector<typename Adapter::Timer*> _timers;

        /// rounds per run.
        size_t _rounds;

        /// churn task.
        typename Adapter::Task _start;

        /// event loop adapter.
        Adapter* _adapter = nullptr;

        /// completion flag.
        Done _done;
    };

    /**
     * @brief background load of an event loop: native posts from another thread and a periodic timer.
     */
    template <typename Adapter>
    class Background final
    {
    public:
        /**
         * @brief create instance.
         * @param postInterval interval between two posts.
         * @param timerPeriod period of the timer.
         */
        Background (std::chrono::nanoseconds postInterval, std::chrono::nanoseconds timerPeriod)
        : _postInterval (postInterval)
        , _timerPeriod (timerPeriod)
        {
            for (Slot& slot : _slots)
            {
                slot.task.ctx = &slot;
                slot.task.fn = [] (TaskBase* base) {
                    auto& slot = *static_cast<Slot*> (base->ctx);
                    auto& self = *slot.self;
                    self._posts.store (self._posts.load (std::memory_order_relaxed) + 1, std::memory_order_relaxed);
                    slot.busy.store (false, std::memory_order_release);
                };
                slot.self = this;
            }
        }

        /**
         * @brief copy constructor.
         * @param other other object to copy.
         */
        Background (const Background& other) = delete;

        /**
         * @brief copy assignment operator.
         * @param other other object to copy.
         * @return current object.
         */
        Background& operator= (const Background& other) = delete;

        /**
         * @brief move constructor.
         * @param other other object to move.
         */
        Background (Background&& other) = delete;

        /**
         * @brief move assignment operator.
         * @param other other object to move.
         * @return current object.
         */
        Background& operator= (Background&& other) = delete;

        /**
         * @brief stop the load.
         */
        ~Background ()
        {
            if (_adapter == nullptr)
            {
                return;
            }
            _stop.store (true, std::memory_order_relaxed);
            _poster.join ();
            for (Slot& slot : _slots)
            {
                while (slot.busy.load (std::memory_order_acquire))
                {
                    IO_BENCH_PAUSE ();
                }
            }
            runOnLoop (*_adapter, [this] {
                _adapter->cancel (_timer);
            });
        }

        /**
         * @brief start the timer and the poster thread.
         * @param adapter event loop adapter.
         */
        void start (Adapter& adapter)
        {
            _adapter = &adapter;
            runOnLoop (adapter, [this] {
                _timer = _adapter->timer (&Background::onTimer, this);
                _adapter->arm (_timer, _timerPeriod);
            });
            _poster = std::thread ([this] {
                pinSelf (posterCpu ());
                prctl (PR_SET_TIMERSLACK, 1, 0, 0, 0);
                timespec next{};
                clock_gettime (CLOCK_MONOTONIC, &next);
                size_t index = 0;
                while (!_stop.load (std::memory_order_relaxed))
                {
                    next.tv_nsec += static_cast<long> (_postInterval.count ());
                    while (next.tv_nsec >= 1'000'000'000)
                    {
                        next.tv_nsec -= 1'000'000'000;
                        ++next.tv_sec;
                    }
                    clock_nanosleep (CLOCK_MONOTONIC, TIMER_ABSTIME, &next, nullptr);
                    Slot& slot = _slots[index];
                    if (slot.busy.exchange (true, std::memory_order_acquire))
                    {
                        _skipped.store (_skipped.load (std::memory_order_relaxed) + 1, std::memory_order_relaxed);
                        continue;
                    }
                    index = (index + 1) % _slots.size ();
                    postRetry (*_adapter, slot.task);
                }
            });
        }

        /**
         * @brief get the posts run so far.
         * @return posts run.
         */
        uint64_t posts () const noexcept
        {
            return _posts.load (std::memory_order_relaxed);
        }

        /**
         * @brief get the timer expiries so far.
         * @return timer expiries.
         */
        uint64_t expiries () const noexcept
        {
            return _expiries.load (std::memory_order_relaxed);
        }

        /**
         * @brief get the posts skipped so far.
         * @return posts skipped while every task was pending.
         */
        uint64_t skipped () const noexcept
        {
            return _skipped.load (std::memory_order_relaxed);
        }

    private:
        /**
         * @brief posted task and its state.
         */
        struct Slot
        {
            typename Adapter::Task task;                /**< posted task. */
            Background* self = nullptr;                 /**< owning load. */
            alignas (64) std::atomic<bool> busy{false}; /**< task pending on the loop. */
        };

        static_assert (sizeof (Slot) % 64 == 0, "pending flags must not share a cache line with another slot");

        /**
         * @brief count an expiry and re-arm the timer.
         * @param ctx background load.
         */
        static void onTimer (void* ctx)
        {
            auto& self = *static_cast<Background*> (ctx);
            self._expiries.store (self._expiries.load (std::memory_order_relaxed) + 1, std::memory_order_relaxed);
            self._adapter->arm (self._timer, self._timerPeriod);
        }

        /// interval between two posts.
        std::chrono::nanoseconds _postInterval;

        /// period of the timer.
        std::chrono::nanoseconds _timerPeriod;

        /// posted tasks.
        std::array<Slot, 64> _slots;

        /// event loop adapter.
        Adapter* _adapter = nullptr;

        /// periodic timer.
        typename Adapter::Timer* _timer = nullptr;

        /// poster thread.
        std::thread _poster;

        /// stop request.
        alignas (64) std::atomic<bool> _stop{false};

        /// posts run, written by the loop.
        alignas (64) std::atomic<uint64_t> _posts{0};

        /// timer expiries, written by the loop.
        alignas (64) std::atomic<uint64_t> _expiries{0};

        /// posts skipped, written by the poster.
        alignas (64) std::atomic<uint64_t> _skipped{0};
    };
}

#endif
