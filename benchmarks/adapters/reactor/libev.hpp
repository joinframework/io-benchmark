#pragma once

// libev reactor adapter: one ev_io watcher per descriptor, its events changed with ev_io_set. The backend is chosen at
// runtime with the ev_loop_new flags. libev has no native cross-thread post: tasks go through the shared TaskQueue
// and an ev_async watcher.

#include <ev.h>

#include <memory>
#include <vector>

#include "common/reactor_scenarios.hpp"
#include "common/task_queue.hpp"

template <typename Derived>
class LibevReactorBase
{
public:
    using Task = QueuedTask;

    struct Watch
    {
        ev_io io{};
        int fd = -1;
        int events = 0;
        ReadyCallback cb = nullptr;
        void* ctx = nullptr;
    };

    LibevReactorBase ()
    {
        _loop = ev_loop_new (Derived::backend | EVFLAG_NOENV);
        if (!_loop || ev_backend (_loop) != Derived::backend)
        {
            fatal ("ev_loop_new", ENOTSUP);
        }
        ev_async_init (&_async, &LibevReactorBase::onAsync);
        _async.data = this;
        ev_async_start (_loop, &_async);

        _thread.start ([this] {
            ev_run (_loop, 0);
        });
    }

    ~LibevReactorBase ()
    {
        Task stop;
        stop.ctx = this;
        stop.fn = [] (TaskBase* base) {
            ev_break (static_cast<LibevReactorBase*> (base->ctx)->_loop, EVBREAK_ALL);
        };
        post (stop);
        _thread.join ();
        for (auto& watch : _watches)
        {
            ev_io_stop (_loop, &watch->io);
        }
        _watches.clear ();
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

    Watch* watch (int fd, bool read, bool write, ReadyCallback cb, void* ctx)
    {
        auto watch = std::make_unique<Watch> ();
        watch->fd = fd;
        watch->cb = cb;
        watch->ctx = ctx;
        ev_io_init (&watch->io, &LibevReactorBase::onIo, fd, 0);
        watch->io.data = watch.get ();
        _watches.push_back (std::move (watch));
        want (_watches.back ().get (), read, write);
        return _watches.back ().get ();
    }

    void want (Watch* watch, bool read, bool write)
    {
        const int events = (read ? EV_READ : 0) | (write ? EV_WRITE : 0);
        if (events == watch->events)
        {
            return;
        }
        ev_io_stop (_loop, &watch->io);
        if (events != 0)
        {
            ev_io_set (&watch->io, watch->fd, events);
            ev_io_start (_loop, &watch->io);
        }
        watch->events = events;
    }

private:
    static void onAsync (struct ev_loop*, ev_async* w, int)
    {
        static_cast<LibevReactorBase*> (w->data)->_queue.drain ();
    }

    static void onIo (struct ev_loop*, ev_io* io, int revents)
    {
        auto* watch = static_cast<Watch*> (io->data);
        uint32_t events = 0;
        if (revents & (EV_READ | EV_ERROR))
        {
            events |= ReadyRead;
        }
        if (revents & (EV_WRITE | EV_ERROR))
        {
            events |= ReadyWrite;
        }
        watch->cb (watch->ctx, events);
    }

    struct ev_loop* _loop = nullptr;
    ev_async _async{};
    TaskQueue _queue;
    std::vector<std::unique_ptr<Watch>> _watches;
    LoopThread _thread;
};

struct LibevEpollAdapter : LibevReactorBase<LibevEpollAdapter>
{
    static constexpr const char* name = "libev/epoll";
    static constexpr unsigned backend = EVBACKEND_EPOLL;
};

struct LibevPollAdapter : LibevReactorBase<LibevPollAdapter>
{
    static constexpr const char* name = "libev/poll";
    static constexpr unsigned backend = EVBACKEND_POLL;
};

struct LibevIoUringAdapter : LibevReactorBase<LibevIoUringAdapter>
{
    static constexpr const char* name = "libev/io_uring";
    static constexpr unsigned backend = EVBACKEND_IOURING;
};
