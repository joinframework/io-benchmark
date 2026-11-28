#pragma once

// libev adapter. The backend is chosen at runtime with the ev_loop_new flags; libev has no native cross-thread post,
// so tasks go through the shared TaskQueue and an ev_async watcher.

#include <ev.h>

#include <memory>
#include <vector>

#include <unistd.h>

#include "common/reactor.hpp"
#include "common/task_queue.hpp"

struct LibevStream : ReactorStream
{
    ev_io rw{};
    ev_io ww{};
    ev_io wdone{};
    void* owner = nullptr;
};

template <typename Derived>
class LibevAdapterBase : public ReactorIo<LibevAdapterBase<Derived>, LibevStream>
{
    friend class ReactorIo<LibevAdapterBase<Derived>, LibevStream>;

public:
    using Stream = LibevStream;
    using Task = QueuedTask;

    LibevAdapterBase ()
    {
        _loop = ev_loop_new (Derived::backend | EVFLAG_NOENV);
        if (!_loop || ev_backend (_loop) != Derived::backend)
        {
            fatal ("ev_loop_new", ENOTSUP);
        }
        ev_async_init (&_async, &LibevAdapterBase::onAsync);
        _async.data = this;
        ev_async_start (_loop, &_async);

        _thread.start ([this] {
            ev_run (_loop, 0);
        });
    }

    ~LibevAdapterBase ()
    {
        Task stop;
        stop.ctx = this;
        stop.fn = [] (TaskBase* base) {
            ev_break (static_cast<LibevAdapterBase*> (base->ctx)->_loop, EVBREAK_ALL);
        };
        post (stop);
        _thread.join ();
        for (auto& stream : _streams)
        {
            ev_io_stop (_loop, &stream->rw);
            ev_io_stop (_loop, &stream->ww);
            ::close (stream->fd);
        }
        _streams.clear ();
        ev_async_stop (_loop, &_async);
        ev_loop_destroy (_loop);
    }

    const LoopThread& thread () const noexcept
    {
        return _thread;
    }

    bool post (Task& task)
    {
        _queue.push (task);
        ev_async_send (_loop, &_async);
        return true;
    }

    Stream* open (int fd, Proto proto)
    {
        auto stream = std::make_unique<Stream> ();
        stream->fd = fd;
        stream->proto = proto;
        stream->owner = this;
        ev_io_init (&stream->rw, &LibevAdapterBase::onRead, fd, EV_READ);
        ev_io_init (&stream->ww, &LibevAdapterBase::onWrite, fd, EV_WRITE);
        ev_io_init (&stream->wdone, &LibevAdapterBase::onWriteDone, fd, EV_WRITE);
        stream->rw.data = stream->ww.data = stream->wdone.data = stream.get ();
        _streams.push_back (std::move (stream));
        return _streams.back ().get ();
    }

private:
    void armRead (Stream* s)
    {
        ev_io_start (_loop, &s->rw);
    }

    void disarmRead (Stream* s)
    {
        ev_io_stop (_loop, &s->rw);
    }

    void armWrite (Stream* s)
    {
        ev_io_start (_loop, &s->ww);
    }

    void disarmWrite (Stream* s)
    {
        ev_io_stop (_loop, &s->ww);
    }

    void deferWrite (Stream* s)
    {
        ev_feed_event (_loop, &s->wdone, EV_CUSTOM);
    }

    static LibevAdapterBase* owner (ev_io* w)
    {
        return static_cast<LibevAdapterBase*> (static_cast<Stream*> (w->data)->owner);
    }

    static void onAsync (struct ev_loop*, ev_async* w, int)
    {
        static_cast<LibevAdapterBase*> (w->data)->_queue.drain ();
    }

    static void onRead (struct ev_loop*, ev_io* w, int)
    {
        owner (w)->onReadable (static_cast<Stream*> (w->data));
    }

    static void onWrite (struct ev_loop*, ev_io* w, int)
    {
        owner (w)->onWritable (static_cast<Stream*> (w->data));
    }

    static void onWriteDone (struct ev_loop*, ev_io* w, int)
    {
        owner (w)->onWriteDeferred (static_cast<Stream*> (w->data));
    }

    struct ev_loop* _loop = nullptr;
    ev_async _async{};
    TaskQueue _queue;
    std::vector<std::unique_ptr<Stream>> _streams;
    LoopThread _thread;
};

struct LibevEpollAdapter : LibevAdapterBase<LibevEpollAdapter>
{
    static constexpr const char* name = "libev/epoll";
    static constexpr unsigned backend = EVBACKEND_EPOLL;
};

struct LibevPollAdapter : LibevAdapterBase<LibevPollAdapter>
{
    static constexpr const char* name = "libev/poll";
    static constexpr unsigned backend = EVBACKEND_POLL;
};

struct LibevIoUringAdapter : LibevAdapterBase<LibevIoUringAdapter>
{
    static constexpr const char* name = "libev/io_uring";
    static constexpr unsigned backend = EVBACKEND_IOURING;
};
