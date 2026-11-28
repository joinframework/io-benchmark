#pragma once

// Boost.Asio adapter. The backend is chosen at compile time: epoll by default, io_uring when the target defines
// BOOST_ASIO_HAS_IO_URING and BOOST_ASIO_DISABLE_EPOLL (see benchmarks/CMakeLists.txt).

#include <boost/asio/executor_work_guard.hpp>
#include <boost/asio/io_context.hpp>
#include <boost/asio/ip/tcp.hpp>
#include <boost/asio/ip/udp.hpp>
#include <boost/asio/post.hpp>

#include <memory>
#include <optional>
#include <vector>

#include "common/proactor_scenarios.hpp"

class AsioAdapterBase
{
public:
    struct Task : TaskBase
    {
    };

    struct Stream
    {
        Proto proto;
        std::optional<boost::asio::ip::tcp::socket> tcp;
        std::optional<boost::asio::ip::udp::socket> udp;
        IoCallback rcb = nullptr;
        void* rctx = nullptr;
        IoCallback wcb = nullptr;
        void* wctx = nullptr;
    };

    AsioAdapterBase ()
    : _ioc (1)  // a single thread runs the io_context.
    , _work (boost::asio::make_work_guard (_ioc))
    {
        _thread.start ([this] {
            _ioc.run ();
        });
    }

    ~AsioAdapterBase ()
    {
        _work.reset ();
        _ioc.stop ();
        _thread.join ();
        _streams.clear ();
    }

    const LoopThread& thread () const noexcept
    {
        return _thread;
    }

    bool post (Task& task)
    {
        boost::asio::post (_ioc, [&task] {
            task.fn (&task);
        });
        return true;
    }

    Stream* open (int fd, Proto proto)
    {
        auto stream = std::make_unique<Stream> ();
        stream->proto = proto;
        if (proto == Proto::Tcp)
        {
            stream->tcp.emplace (_ioc, boost::asio::ip::tcp::v4 (), fd);
        }
        else
        {
            stream->udp.emplace (_ioc, boost::asio::ip::udp::v4 (), fd);
        }
        _streams.push_back (std::move (stream));
        return _streams.back ().get ();
    }

    void read (Stream* s, char* data, size_t size, IoCallback cb, void* ctx)
    {
        s->rcb = cb;
        s->rctx = ctx;
        auto handler = [s] (const boost::system::error_code& ec, size_t n) {
            s->rcb (s->rctx, ec ? -static_cast<ssize_t> (ec.value ()) : static_cast<ssize_t> (n));
        };
        if (s->proto == Proto::Tcp)
        {
            s->tcp->async_receive (boost::asio::buffer (data, size), handler);
        }
        else
        {
            s->udp->async_receive (boost::asio::buffer (data, size), handler);
        }
    }

    void write (Stream* s, const char* data, size_t size, IoCallback cb, void* ctx)
    {
        s->wcb = cb;
        s->wctx = ctx;
        auto handler = [s] (const boost::system::error_code& ec, size_t n) {
            s->wcb (s->wctx, ec ? -static_cast<ssize_t> (ec.value ()) : static_cast<ssize_t> (n));
        };
        if (s->proto == Proto::Tcp)
        {
            s->tcp->async_send (boost::asio::buffer (data, size), handler);
        }
        else
        {
            s->udp->async_send (boost::asio::buffer (data, size), handler);
        }
    }

    /// submission is immediate (or managed by the loop): nothing to flush.
    void flush () noexcept
    {
    }

private:
    boost::asio::io_context _ioc;
    boost::asio::executor_work_guard<boost::asio::io_context::executor_type> _work;
    std::vector<std::unique_ptr<Stream>> _streams;
    LoopThread _thread;
};

#ifdef BOOST_ASIO_HAS_IO_URING
struct AsioIoUringAdapter : AsioAdapterBase
{
    static constexpr const char* name = "asio/io_uring";
};
#else
struct AsioEpollAdapter : AsioAdapterBase
{
    static constexpr const char* name = "asio/epoll";
};
#endif
