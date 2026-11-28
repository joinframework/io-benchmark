#pragma once

// Pieces shared by both models: posting tasks to the loop, the post scenario and the ping-pong echo client. The
// model-specific scenarios live in proactor_scenarios.hpp (completion: the library performs the I/O) and
// reactor_scenarios.hpp (readiness: the scenario performs the I/O). Every adapter of both models provides:
//
//   struct Adapter
//   {
//       static constexpr const char* name;
//       struct Task : TaskBase { ... };                  // storage a posted task needs (queue link, handler, ...)
//       Adapter ();                                      // create the loop and start it on its LoopThread
//       ~Adapter ();                                     // stop the loop, no callback afterwards
//       const LoopThread& thread () const;
//       bool post (Task& task);                          // any thread: run task.fn on the loop, false if full
//   };

#include "common/loop.hpp"
#include "common/net.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <memory>
#include <vector>

#include <sys/epoll.h>
#include <sys/types.h>

/// a function posted to the event loop.
struct TaskBase
{
    void (*fn) (TaskBase*) = nullptr;
    void* ctx = nullptr;
};

/// post a task, retrying while the adapter queue is full.
template <typename Adapter>
void post_retry (Adapter& adapter, typename Adapter::Task& task)
{
    while (!adapter.post (task))
    {
        IO_BENCH_PAUSE ();
    }
}

/// run body on the event loop and wait for it to return.
template <typename Adapter, typename Body>
void run_on_loop (Adapter& adapter, Body&& body)
{
    struct SyncTask : Adapter::Task
    {
        Done done;
    };

    SyncTask task;
    task.ctx = &body;
    task.fn = [] (TaskBase* base) {
        auto* self = static_cast<SyncTask*> (base);
        (*static_cast<std::remove_reference_t<Body>*> (self->ctx)) ();
        self->done.set ();
    };
    post_retry (adapter, task);
    task.done.wait ();
}

/// abort on a failed or empty transfer.
inline void check_io (ssize_t result, const char* what)
{
    if (result <= 0)
    {
        fatal (what, result < 0 ? static_cast<int> (-result) : EPIPE);
    }
}

/// abort on a transfer that is not complete.
inline void check_full (ssize_t result, size_t expected, const char* what)
{
    check_io (result, what);
    if (static_cast<size_t> (result) != expected)
    {
        fatal (what, EMSGSIZE);
    }
}

/// result of a syscall as a byte count or a negative errno.
inline ssize_t syscall_result (ssize_t n) noexcept
{
    return n == -1 ? -errno : n;
}

/// true if the syscall would have blocked.
inline bool would_block (ssize_t n) noexcept
{
    return n == -1 && (errno == EAGAIN || errno == EWOULDBLOCK);
}

/// a message-size buffer per direction.
inline std::unique_ptr<char[]> make_buffer (size_t size, char fill)
{
    auto buffer = std::make_unique<char[]> (size);
    std::memset (buffer.get (), fill, size);
    return buffer;
}

/**
 * Echo client of the ping-pong scenario, driven by the benchmark thread on its own core with plain non-blocking
 * syscalls busy-polled through epoll: the same client for every library of both models, so that only the server
 * side changes. It owns the client end of every pair; the server end is handed to the scenario. Each client sends a
 * size-byte message and the next one once the whole echo is back; the latency of every round trip is recorded.
 */
class EchoClient
{
public:
    /// allocate buffers, sockets and latency samples, before any memory probe.
    EchoClient (Proto proto, int conns, size_t size, size_t samples)
    : _size (size)
    , _message (make_buffer (size, 'p'))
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
            conn.fds = socket_pair (proto);
            conn.buf = make_buffer (size, 0);
            epoll_event ev{};
            ev.events = EPOLLIN;
            ev.data.ptr = &conn;
            if (epoll_ctl (_epoll, EPOLL_CTL_ADD, conn.fds.first, &ev) == -1)
            {
                fatal ("epoll_ctl");
            }
        }
    }

    EchoClient (const EchoClient&) = delete;
    EchoClient& operator= (const EchoClient&) = delete;

    /// close the client ends, the server ends belong to the scenario.
    ~EchoClient ()
    {
        for (Conn& conn : _conns)
        {
            close (conn.fds.first);
        }
        close (_epoll);
    }

    /// number of connections.
    size_t conns () const noexcept
    {
        return _conns.size ();
    }

    /// server end of a connection.
    int server (size_t i) const noexcept
    {
        return _conns[i].fds.second;
    }

    /// run perConn round trips on every connection.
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
                if (would_block (result))
                {
                    continue;
                }
                check_io (syscall_result (result), "client read");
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

    /// forget the samples recorded so far.
    void clearLatencies () noexcept
    {
        _latencies.clear ();
    }

    /// round-trip latencies recorded since the last clear, in nanoseconds.
    std::vector<uint32_t>& latencies () noexcept
    {
        return _latencies;
    }

private:
    struct Conn
    {
        FdPair fds{-1, -1};
        std::unique_ptr<char[]> buf;
        std::chrono::steady_clock::time_point sent;
        size_t got = 0;
        uint64_t left = 0;
    };

    void send (Conn& conn)
    {
        conn.got = 0;
        conn.sent = std::chrono::steady_clock::now ();
        check_full (syscall_result (::send (conn.fds.first, _message.get (), _size, MSG_NOSIGNAL)), _size,
                    "client write");
    }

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

    size_t _size;
    std::unique_ptr<char[]> _message;
    std::vector<Conn> _conns;
    std::vector<epoll_event> _events;
    int _epoll;
    std::vector<uint32_t> _latencies;
};

/**
 * Post: the benchmark thread posts burst tasks to the event loop and waits for the last one to run.
 * A burst of 1 measures the cross-thread wakeup round trip, a large burst the posting throughput.
 */
template <typename Adapter>
class Post
{
public:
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

    void setup (Adapter& adapter)
    {
        _adapter = &adapter;
    }

    void run ()
    {
        _count.store (0, std::memory_order_relaxed);
        _done.reset ();
        for (size_t i = 0; i < _burst; ++i)
        {
            post_retry (*_adapter, _tasks[i]);
        }
        _done.wait ();
    }

private:
    static void onTask (TaskBase* base)
    {
        auto& self = *static_cast<Post*> (base->ctx);
        // single writer: the loop thread.
        const size_t count = self._count.load (std::memory_order_relaxed) + 1;
        self._count.store (count, std::memory_order_relaxed);
        if (count == self._burst)
        {
            self._done.set ();
        }
    }

    size_t _burst;
    std::unique_ptr<typename Adapter::Task[]> _tasks;
    Adapter* _adapter = nullptr;
    std::atomic<size_t> _count{0};
    Done _done;
};
