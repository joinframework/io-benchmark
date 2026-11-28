#pragma once

// Join adapter. The backend is chosen at compile time: epoll by default, io_uring when linked against join::io_uring
// (JOIN_HAS_IO_URING), where the policy selects the event loop (default, hybrid or sqpoll).

#include <join/async_datagram_socket.hpp>
#include <join/clock.hpp>
#include <join/async_stream_socket.hpp>
#include <join/proactor.hpp>
#include <join/protocol.hpp>

#include <atomic>
#include <memory>
#include <vector>

#include <sys/socket.h>
#include <unistd.h>

#include "common/proactor_scenarios.hpp"

template <typename Proactor>
class JoinAdapterBase
{
public:
    using TcpSocket = join::BasicAsyncStreamSocket<join::Tcp, Proactor>;
    using UdpSocket = join::BasicAsyncDatagramSocket<join::Udp, Proactor>;

    struct Task : TaskBase
    {
        typename Proactor::InvokeHandler handler;
        bool bound = false;
    };

    struct Stream
    {
        JoinAdapterBase* owner = nullptr;
        Proto proto;
        std::unique_ptr<TcpSocket> tcp;
        std::unique_ptr<UdpSocket> udp;
        IoCallback rcb = nullptr;
        void* rctx = nullptr;
        IoCallback wcb = nullptr;
        void* wctx = nullptr;
    };

    JoinAdapterBase ()
    {
        // the proactor backoff measures its spin and yield phases with Rdtsc: uncalibrated, it never stops spinning.
        join::Rdtsc::calibrate ();
        _thread.start ([this] {
            _proactor.run ();
        });
        while (!_proactor.isRunning ())
        {
            IO_BENCH_PAUSE ();
        }
    }

    ~JoinAdapterBase ()
    {
        // stop () cancels the operations in flight: their completions must not reach the scenario.
        _stopping.store (true, std::memory_order_relaxed);
        _proactor.stop (true);
        _thread.join ();
        _streams.clear ();
    }

    const LoopThread& thread () const noexcept
    {
        return _thread;
    }

    bool post (Task& task)
    {
        if (!task.bound)
        {
            task.handler = [&task] () {
                task.fn (&task);
            };
            task.bound = true;
        }
        return _proactor.invoke (&task.handler, false) == 0;
    }

    Stream* open (int fd, Proto proto)
    {
        auto stream = std::make_unique<Stream> ();
        stream->owner = this;
        stream->proto = proto;

        sockaddr_storage local{}, remote{};
        socklen_t localLen = sizeof (local), remoteLen = sizeof (remote);
        if (getsockname (fd, reinterpret_cast<sockaddr*> (&local), &localLen) == -1 ||
            getpeername (fd, reinterpret_cast<sockaddr*> (&remote), &remoteLen) == -1)
        {
            fatal ("getsockname");
        }

        if (proto == Proto::Tcp)
        {
            join::Tcp::Socket sock (fd, join::Tcp::Endpoint (reinterpret_cast<sockaddr*> (&remote), remoteLen));
            stream->tcp = std::make_unique<TcpSocket> (std::move (sock), _proactor);
        }
        else
        {
            // a join datagram socket cannot adopt a descriptor: reopen one on the same addresses (setup only).
            close (fd);
            stream->udp = std::make_unique<UdpSocket> (_proactor);
            if (stream->udp->open (join::Udp::v4 ()) == -1 ||
                stream->udp->bind (join::Udp::Endpoint (reinterpret_cast<sockaddr*> (&local), localLen)) == -1 ||
                stream->udp->connect (join::Udp::Endpoint (reinterpret_cast<sockaddr*> (&remote), remoteLen)) == -1)
            {
                fatal ("join udp socket", join::lastError.value ());
            }
        }

        _streams.push_back (std::move (stream));
        return _streams.back ().get ();
    }

    void read (Stream* s, char* data, size_t size, IoCallback cb, void* ctx)
    {
        s->rcb = cb;
        s->rctx = ctx;
        auto handler = [s] (const std::error_code& ec, const char*, size_t n, bool) {
            if (JOIN_UNLIKELY (s->owner->_stopping.load (std::memory_order_relaxed)))
            {
                return;
            }
            s->rcb (s->rctx, ec ? -static_cast<ssize_t> (ec.value ()) : static_cast<ssize_t> (n));
        };
        ssize_t res = s->proto == Proto::Tcp ? s->tcp->asyncRead (handler, data, size, false)
                                             : s->udp->asyncRead (handler, data, size, false);
        if (res == -1)
        {
            fatal ("join asyncRead", join::lastError.value ());
        }
    }

    void write (Stream* s, const char* data, size_t size, IoCallback cb, void* ctx)
    {
        s->wcb = cb;
        s->wctx = ctx;
        auto handler = [s] (const std::error_code& ec, size_t n) {
            if (JOIN_UNLIKELY (s->owner->_stopping.load (std::memory_order_relaxed)))
            {
                return;
            }
            s->wcb (s->wctx, ec ? -static_cast<ssize_t> (ec.value ()) : static_cast<ssize_t> (n));
        };
        ssize_t res = s->proto == Proto::Tcp ? s->tcp->asyncWrite (handler, data, size, false)
                                             : s->udp->asyncWrite (handler, data, size, false);
        if (res == -1)
        {
            fatal ("join asyncWrite", join::lastError.value ());
        }
    }


    /// operations are queued with flush = false and submitted here, once per callback, with everything it queued.
    void flush () noexcept
    {
#ifdef JOIN_HAS_IO_URING
        if (_proactor.flush () == -1)
        {
            fatal ("join flush", join::lastError.value ());
        }
#endif
    }
private:
    Proactor _proactor;
    std::atomic<bool> _stopping{false};
    std::vector<std::unique_ptr<Stream>> _streams;
    LoopThread _thread;
};

#ifdef JOIN_HAS_IO_URING
struct JoinIoUringDefaultAdapter : JoinAdapterBase<join::Proactor>
{
    static constexpr const char* name = "join/io_uring_default";
};

struct JoinIoUringHybridAdapter : JoinAdapterBase<join::HybridProactor>
{
    static constexpr const char* name = "join/io_uring_hybrid";
};

/// SQPOLL policy with the kernel submission thread pinned to SQPOLL_CPU, off the loop and benchmark CPUs.
struct BenchSqpollPolicy : join::IoSqpollPolicy
{
    static constexpr uint32_t sqThreadCpu = SQPOLL_CPU;
};

struct JoinIoUringSqpollAdapter : JoinAdapterBase<join::BasicProactor<BenchSqpollPolicy>>
{
    static constexpr const char* name = "join/io_uring_sqpoll";
};
#else
struct JoinEpollAdapter : JoinAdapterBase<join::Proactor>
{
    static constexpr const char* name = "join/epoll";
};
#endif
