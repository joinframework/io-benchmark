#pragma once

// ACE reactor adapter: ACE_Reactor over ACE_Dev_Poll_Reactor (epoll), one ACE_Event_Handler per descriptor, its mask
// changed with mask_ops. Tasks are posted with the reactor's own notification (ACE_Reactor::notify).

#include <ace/Dev_Poll_Reactor.h>
#include <ace/Event_Handler.h>
#include <ace/Init_ACE.h>
#include <ace/Reactor.h>
#include <ace/Thread.h>

#include <memory>
#include <vector>

#include "common/reactor_scenarios.hpp"

/// ACE::init () once per process: ACE does not survive ACE::fini () followed by ACE::init ().
struct AceInit
{
    AceInit ()
    {
        static const int initialized = ACE::init ();
        static_cast<void> (initialized);
    }
};

class AceReactorAdapter
{
public:
    static constexpr const char* name = "ace/epoll";

    struct Task : TaskBase, ACE_Event_Handler
    {
        int handle_exception (ACE_HANDLE) override
        {
            fn (this);
            return 0;
        }
    };

    struct Watch : ACE_Event_Handler
    {
        ACE_HANDLE fd = ACE_INVALID_HANDLE;
        ReadyCallback cb = nullptr;
        void* ctx = nullptr;
        ACE_Reactor_Mask mask = ACE_Event_Handler::NULL_MASK;

        ACE_HANDLE get_handle () const override
        {
            return fd;
        }

        int handle_input (ACE_HANDLE) override
        {
            cb (ctx, ReadyRead);
            return 0;
        }

        int handle_output (ACE_HANDLE) override
        {
            cb (ctx, ReadyWrite);
            return 0;
        }
    };

    AceReactorAdapter ()
    : _reactor (&_impl)
    {
        _thread.start ([this] {
            _reactor.owner (ACE_Thread::self ());
            _reactor.run_reactor_event_loop ();
        });
    }

    ~AceReactorAdapter ()
    {
        _reactor.end_reactor_event_loop ();
        _thread.join ();
        for (auto& watch : _watches)
        {
            if (watch->mask != ACE_Event_Handler::NULL_MASK)
            {
                _reactor.remove_handler (watch->fd, ACE_Event_Handler::ALL_EVENTS_MASK | ACE_Event_Handler::DONT_CALL);
            }
        }
        _watches.clear ();
        _reactor.close ();
    }

    const LoopThread& thread () const noexcept
    {
        return _thread;
    }

    bool post (Task& task)
    {
        return _reactor.notify (&task, ACE_Event_Handler::EXCEPT_MASK) == 0;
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
        ACE_Reactor_Mask mask = ACE_Event_Handler::NULL_MASK;
        if (read)
        {
            mask |= ACE_Event_Handler::READ_MASK;
        }
        if (write)
        {
            mask |= ACE_Event_Handler::WRITE_MASK;
        }
        if (mask == watch->mask)
        {
            return;
        }
        int err = 0;
        if (watch->mask == ACE_Event_Handler::NULL_MASK)
        {
            err = _reactor.register_handler (watch->fd, watch, mask);
        }
        else if (mask == ACE_Event_Handler::NULL_MASK)
        {
            err = _reactor.remove_handler (watch->fd,
                                           ACE_Event_Handler::ALL_EVENTS_MASK | ACE_Event_Handler::DONT_CALL);
        }
        else
        {
            err = _reactor.mask_ops (watch->fd, mask, ACE_Reactor::SET_MASK);
        }
        if (err == -1)
        {
            fatal ("ace reactor");
        }
        watch->mask = mask;
    }

private:
    AceInit _init;
    ACE_Dev_Poll_Reactor _impl;
    ACE_Reactor _reactor;
    std::vector<std::unique_ptr<Watch>> _watches;
    LoopThread _thread;
};
