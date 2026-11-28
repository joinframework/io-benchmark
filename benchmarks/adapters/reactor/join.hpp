#pragma once

// Join reactor adapter: join::Reactor (epoll), one EventHandler per watched descriptor, level-triggered.

#include <join/clock.hpp>
#include <join/reactor.hpp>

#include <memory>
#include <vector>

#include "common/reactor_scenarios.hpp"

class JoinReactorAdapter
{
public:
    static constexpr const char* name = "join/epoll";

    struct Task : TaskBase
    {
        join::Reactor::InvokeHandler handler;
        bool bound = false;
    };

    struct Watch : join::EventHandler
    {
        int fd = -1;
        ReadyCallback cb = nullptr;
        void* ctx = nullptr;

    protected:
        void onEvent (int, uint32_t revents) override
        {
            uint32_t events = 0;
            if (revents & (EPOLLIN | EPOLLRDHUP | EPOLLHUP | EPOLLERR))
            {
                events |= ReadyRead;
            }
            if (revents & (EPOLLOUT | EPOLLHUP | EPOLLERR))
            {
                events |= ReadyWrite;
            }
            cb (ctx, events);
        }
    };

    JoinReactorAdapter ()
    {
        // the reactor waits with a Backoff timed by Rdtsc: uncalibrated, it never stops spinning.
        join::Rdtsc::calibrate ();
        _thread.start ([this] {
            _reactor.run ();
        });
        while (!_reactor.isRunning ())
        {
            IO_BENCH_PAUSE ();
        }
    }

    ~JoinReactorAdapter ()
    {
        _reactor.stop ();
        _thread.join ();
        _watches.clear ();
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
        return _reactor.invoke (&task.handler, false) == 0;
    }

    Watch* watch (int fd, bool read, bool write, ReadyCallback cb, void* ctx)
    {
        auto watch = std::make_unique<Watch> ();
        watch->fd = fd;
        watch->cb = cb;
        watch->ctx = ctx;
        _watches.push_back (std::move (watch));
        want (_watches.back ().get (), read, write);
        return _watches.back ().get ();
    }

    void want (Watch* watch, bool read, bool write)
    {
        int err = 0;
        if (read || write)
        {
            err = _reactor.addHandler (watch->fd, watch, read, write);
        }
        else
        {
            err = unwatch (_reactor, watch);
        }
        if (err == -1 && (read || write))
        {
            fatal ("join reactor", join::lastError.value ());
        }
    }

private:
    /// stop watching, whether the reactor takes the handler or its descriptor.
    template <typename Reactor, typename Handler>
    static int unwatch (Reactor& reactor, Handler* handler)
    {
        if constexpr (requires { reactor.delHandler (handler); })
        {
            return reactor.delHandler (handler);
        }
        else
        {
            return reactor.delHandler (handler->fd);
        }
    }

    join::Reactor _reactor;
    std::vector<std::unique_ptr<Watch>> _watches;
    LoopThread _thread;
};
