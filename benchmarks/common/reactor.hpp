#pragma once

// Completion-based read/write on top of a readiness-based loop (libevent, libev), shared by both adapters so that
// they run the same code. It follows what the epoll backends of Asio and Join do internally:
//   - the read watcher stays armed between reads and is only disarmed when it fires with no read pending, so the
//     steady state of every scenario costs no epoll_ctl;
//   - a write is attempted immediately and only waits for writability on EAGAIN;
//   - the completion of an immediate write is deferred to the loop, never delivered inline.
//
// The adapter derives its stream from ReactorStream and provides:
//   void armRead (Stream*), disarmRead (Stream*), armWrite (Stream*), disarmWrite (Stream*), deferWrite (Stream*)
// and calls onReadable / onWritable / onWriteDeferred from its watcher callbacks.

#include "common/scenarios.hpp"

#include <cerrno>

#include <sys/socket.h>

struct ReactorStream
{
    int fd = -1;
    Proto proto = Proto::Tcp;

    char* rbuf = nullptr;
    size_t rlen = 0;
    IoCallback rcb = nullptr;
    void* rctx = nullptr;
    bool rpending = false;
    bool rarmed = false;

    const char* wbuf = nullptr;
    size_t wlen = 0;
    IoCallback wcb = nullptr;
    void* wctx = nullptr;
    ssize_t wresult = 0;
};

template <typename Adapter, typename Stream>
class ReactorIo
{
public:
    void read (Stream* s, char* data, size_t size, IoCallback cb, void* ctx)
    {
        s->rbuf = data;
        s->rlen = size;
        s->rcb = cb;
        s->rctx = ctx;
        s->rpending = true;
        if (!s->rarmed)
        {
            s->rarmed = true;
            self ().armRead (s);
        }
    }

    void write (Stream* s, const char* data, size_t size, IoCallback cb, void* ctx)
    {
        s->wcb = cb;
        s->wctx = ctx;
        ssize_t n = ::send (s->fd, data, size, MSG_NOSIGNAL);
        if (n == -1 && (errno == EAGAIN || errno == EWOULDBLOCK))
        {
            s->wbuf = data;
            s->wlen = size;
            self ().armWrite (s);
            return;
        }
        s->wresult = n == -1 ? -errno : n;
        self ().deferWrite (s);
    }

    /// read () arms a watcher and write () sends right away: nothing to flush.
    void flush () noexcept
    {
    }

protected:
    void onReadable (Stream* s)
    {
        if (!s->rpending)
        {
            s->rarmed = false;
            self ().disarmRead (s);
            return;
        }
        ssize_t n = ::recv (s->fd, s->rbuf, s->rlen, 0);
        if (n == -1 && (errno == EAGAIN || errno == EWOULDBLOCK))
        {
            return;
        }
        s->rpending = false;
        s->rcb (s->rctx, n == -1 ? -errno : n);
    }

    void onWritable (Stream* s)
    {
        ssize_t n = ::send (s->fd, s->wbuf, s->wlen, MSG_NOSIGNAL);
        if (n == -1 && (errno == EAGAIN || errno == EWOULDBLOCK))
        {
            return;
        }
        self ().disarmWrite (s);
        s->wcb (s->wctx, n == -1 ? -errno : n);
    }

    void onWriteDeferred (Stream* s)
    {
        s->wcb (s->wctx, s->wresult);
    }

private:
    Adapter& self () noexcept
    {
        return static_cast<Adapter&> (*this);
    }
};
