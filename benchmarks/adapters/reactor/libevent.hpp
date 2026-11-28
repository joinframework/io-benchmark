#pragma once

// libevent reactor adapter: one persistent event per descriptor, reassigned when its events change. The backend is
// chosen at runtime by excluding every other method from the event_config. Thread support (evthread_use_pthreads)
// is required to activate events from the benchmark thread.

#include <event2/event.h>
#include <event2/event_struct.h>
#include <event2/thread.h>

#include <cstring>
#include <memory>
#include <vector>

#include "common/reactor_scenarios.hpp"

template <typename Derived>
class LibeventReactorBase
{
public:
    struct Task : TaskBase
    {
        event ev{};
        bool bound = false;
    };

    struct Watch
    {
        event* ev = nullptr;
        int fd = -1;
        short events = 0;
        ReadyCallback cb = nullptr;
        void* ctx = nullptr;
    };

    LibeventReactorBase ()
    {
        static const int threads = evthread_use_pthreads ();
        if (threads != 0)
        {
            fatal ("evthread_use_pthreads", ENOSYS);
        }

        event_config* config = event_config_new ();
        for (const char* method : {"epoll", "poll", "select"})
        {
            if (std::strcmp (method, Derived::method) != 0)
            {
                event_config_avoid_method (config, method);
            }
        }
        _base = event_base_new_with_config (config);
        event_config_free (config);
        if (!_base || std::strcmp (event_base_get_method (_base), Derived::method) != 0)
        {
            fatal ("event_base_new_with_config", ENOTSUP);
        }

        _thread.start ([this] {
            event_base_loop (_base, EVLOOP_NO_EXIT_ON_EMPTY);
        });
    }

    ~LibeventReactorBase ()
    {
        event_base_loopbreak (_base);
        _thread.join ();
        for (auto& watch : _watches)
        {
            event_free (watch->ev);
        }
        _watches.clear ();
        event_base_free (_base);
    }

    const LoopThread& thread () const noexcept
    {
        return _thread;
    }

    bool post (Task& task)
    {
        if (!task.bound)
        {
            event_assign (&task.ev, _base, -1, 0, &LibeventReactorBase::onTask, &task);
            task.bound = true;
        }
        event_active (&task.ev, EV_TIMEOUT, 1);
        return true;
    }

    Watch* watch (int fd, bool read, bool write, ReadyCallback cb, void* ctx)
    {
        auto watch = std::make_unique<Watch> ();
        watch->fd = fd;
        watch->cb = cb;
        watch->ctx = ctx;
        watch->ev = event_new (_base, fd, EV_PERSIST, &LibeventReactorBase::onEvent, watch.get ());
        _watches.push_back (std::move (watch));
        want (_watches.back ().get (), read, write);
        return _watches.back ().get ();
    }

    void want (Watch* watch, bool read, bool write)
    {
        const short events = static_cast<short> ((read ? EV_READ : 0) | (write ? EV_WRITE : 0));
        if (events == watch->events)
        {
            return;
        }
        event_del (watch->ev);
        if (events != 0)
        {
            event_assign (watch->ev, _base, watch->fd, events | EV_PERSIST, &LibeventReactorBase::onEvent, watch);
            event_add (watch->ev, nullptr);
        }
        watch->events = events;
    }

private:
    static void onTask (evutil_socket_t, short, void* arg)
    {
        auto* task = static_cast<Task*> (arg);
        task->fn (task);
    }

    static void onEvent (evutil_socket_t, short what, void* arg)
    {
        auto* watch = static_cast<Watch*> (arg);
        uint32_t events = 0;
        if (what & EV_READ)
        {
            events |= ReadyRead;
        }
        if (what & EV_WRITE)
        {
            events |= ReadyWrite;
        }
        watch->cb (watch->ctx, events);
    }

    event_base* _base = nullptr;
    std::vector<std::unique_ptr<Watch>> _watches;
    LoopThread _thread;
};

struct LibeventEpollAdapter : LibeventReactorBase<LibeventEpollAdapter>
{
    static constexpr const char* name = "libevent/epoll";
    static constexpr const char* method = "epoll";
};

struct LibeventPollAdapter : LibeventReactorBase<LibeventPollAdapter>
{
    static constexpr const char* name = "libevent/poll";
    static constexpr const char* method = "poll";
};
