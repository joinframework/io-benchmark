#pragma once

// libuv adapter. libuv only drives sockets with epoll on Linux (its io_uring support covers file operations), so it
// has a single configuration. Reads use uv_read_start / uv_udp_recv_start, kept running between reads and stopped
// only when data shows up with no read pending, like the reactor adapters. Writes use uv_write / uv_udp_send, which
// try the send immediately and defer the completion to the loop.

#include <uv.h>

#include <memory>
#include <vector>

#include "common/proactor_scenarios.hpp"
#include "common/task_queue.hpp"

class LibuvAdapter
{
public:
    static constexpr const char* name = "libuv/epoll";

    using Task = QueuedTask;

    struct Stream
    {
        union
        {
            uv_handle_t handle;
            uv_stream_t stream;
            uv_tcp_t tcp;
            uv_udp_t udp;
        };
        Proto proto;
        LibuvAdapter* owner = nullptr;
        char* rbuf = nullptr;
        size_t rlen = 0;
        IoCallback rcb = nullptr;
        void* rctx = nullptr;
        bool rpending = false;
        bool reading = false;
        IoCallback wcb = nullptr;
        void* wctx = nullptr;
        size_t wlen = 0;
        uv_write_t wreq{};
        uv_udp_send_t ureq{};
    };

    LibuvAdapter ()
    {
        check (uv_loop_init (&_loop), "uv_loop_init");
        check (uv_async_init (&_loop, &_async, &LibuvAdapter::onAsync), "uv_async_init");
        _async.data = this;

        _thread.start ([this] {
            uv_run (&_loop, UV_RUN_DEFAULT);
        });
    }

    ~LibuvAdapter ()
    {
        Task stop;
        stop.ctx = this;
        stop.fn = [] (TaskBase* base) {
            auto* self = static_cast<LibuvAdapter*> (base->ctx);
            // closing a handle cancels its requests: their completions must not reach the scenario.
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
        _streams.clear ();
        uv_loop_close (&_loop);
    }

    const LoopThread& thread () const noexcept
    {
        return _thread;
    }

    bool post (Task& task)
    {
        _queue.push (task);
        uv_async_send (&_async);
        return true;
    }

    Stream* open (int fd, Proto proto)
    {
        auto stream = std::make_unique<Stream> ();
        stream->proto = proto;
        stream->owner = this;
        if (proto == Proto::Tcp)
        {
            check (uv_tcp_init (&_loop, &stream->tcp), "uv_tcp_init");
            check (uv_tcp_open (&stream->tcp, fd), "uv_tcp_open");
        }
        else
        {
            check (uv_udp_init (&_loop, &stream->udp), "uv_udp_init");
            check (uv_udp_open (&stream->udp, fd), "uv_udp_open");
        }
        stream->handle.data = stream.get ();
        _streams.push_back (std::move (stream));
        return _streams.back ().get ();
    }

    void read (Stream* s, char* data, size_t size, IoCallback cb, void* ctx)
    {
        s->rbuf = data;
        s->rlen = size;
        s->rcb = cb;
        s->rctx = ctx;
        s->rpending = true;
        if (!s->reading)
        {
            s->reading = true;
            if (s->proto == Proto::Tcp)
            {
                check (uv_read_start (&s->stream, &LibuvAdapter::onAlloc, &LibuvAdapter::onTcpRead), "uv_read_start");
            }
            else
            {
                check (uv_udp_recv_start (&s->udp, &LibuvAdapter::onAlloc, &LibuvAdapter::onUdpRead),
                       "uv_udp_recv_start");
            }
        }
    }

    void write (Stream* s, const char* data, size_t size, IoCallback cb, void* ctx)
    {
        s->wcb = cb;
        s->wctx = ctx;
        s->wlen = size;
        uv_buf_t buf = uv_buf_init (const_cast<char*> (data), static_cast<unsigned> (size));
        if (s->proto == Proto::Tcp)
        {
            s->wreq.data = s;
            check (uv_write (&s->wreq, &s->stream, &buf, 1, &LibuvAdapter::onTcpWrite), "uv_write");
        }
        else
        {
            s->ureq.data = s;
            check (uv_udp_send (&s->ureq, &s->udp, &buf, 1, nullptr, &LibuvAdapter::onUdpWrite), "uv_udp_send");
        }
    }

    /// submission is immediate (or managed by the loop): nothing to flush.
    void flush () noexcept
    {
    }

private:
    static void check (int result, const char* what)
    {
        if (result < 0)
        {
            fatal (what, -result);
        }
    }

    static void onAsync (uv_async_t* handle)
    {
        static_cast<LibuvAdapter*> (handle->data)->_queue.drain ();
    }

    /// hand the pending read buffer to libuv, or an empty one if no read is pending.
    static void onAlloc (uv_handle_t* handle, size_t, uv_buf_t* buf)
    {
        auto* s = static_cast<Stream*> (handle->data);
        if (!s->rpending)
        {
            *buf = uv_buf_init (nullptr, 0);  // read callback gets UV_ENOBUFS and stops reading.
            return;
        }
        *buf = uv_buf_init (s->rbuf, static_cast<unsigned> (s->rlen));
    }

    static void complete (Stream* s, ssize_t nread)
    {
        if (nread == UV_ENOBUFS && !s->rpending)
        {
            s->reading = false;
            if (s->proto == Proto::Tcp)
            {
                uv_read_stop (&s->stream);
            }
            else
            {
                uv_udp_recv_stop (&s->udp);
            }
            return;
        }
        if (nread == 0)
        {
            return;  // EAGAIN.
        }
        if (s->owner->_stopping)
        {
            return;
        }
        s->rpending = false;
        s->rcb (s->rctx, nread == UV_EOF ? 0 : nread);
    }

    static void onTcpRead (uv_stream_t* stream, ssize_t nread, const uv_buf_t*)
    {
        complete (static_cast<Stream*> (stream->data), nread);
    }

    static void onUdpRead (uv_udp_t* udp, ssize_t nread, const uv_buf_t*, const sockaddr*, unsigned)
    {
        complete (static_cast<Stream*> (udp->data), nread);
    }

    static void onTcpWrite (uv_write_t* req, int status)
    {
        auto* s = static_cast<Stream*> (req->data);
        if (s->owner->_stopping)
        {
            return;
        }
        // uv_write completes once the whole buffer is sent.
        s->wcb (s->wctx, status < 0 ? status : static_cast<ssize_t> (s->wlen));
    }

    static void onUdpWrite (uv_udp_send_t* req, int status)
    {
        auto* s = static_cast<Stream*> (req->data);
        if (s->owner->_stopping)
        {
            return;
        }
        s->wcb (s->wctx, status < 0 ? status : static_cast<ssize_t> (s->wlen));
    }

    uv_loop_t _loop{};
    uv_async_t _async{};
    TaskQueue _queue;
    bool _stopping = false;
    std::vector<std::unique_ptr<Stream>> _streams;
    LoopThread _thread;
};
