#pragma once

// libuv reactor adapter: one uv_poll_t handle per descriptor, restarted with the events wanted. libuv has no native
// cross-thread post: tasks go through the shared TaskQueue and a uv_async_t handle.

#include <uv.h>

#include <memory>
#include <vector>

#include "common/reactor_scenarios.hpp"
#include "common/task_queue.hpp"

class LibuvReactorAdapter
{
public:
    static constexpr const char* name = "libuv/epoll";

    using Task = QueuedTask;

    struct Watch
    {
        uv_poll_t poll{};
        int events = 0;
        ReadyCallback cb = nullptr;
        void* ctx = nullptr;
        LibuvReactorAdapter* owner = nullptr;
    };

    LibuvReactorAdapter ()
    {
        check (uv_loop_init (&_loop), "uv_loop_init");
        check (uv_async_init (&_loop, &_async, &LibuvReactorAdapter::onAsync), "uv_async_init");
        _async.data = this;

        _thread.start ([this] {
            uv_run (&_loop, UV_RUN_DEFAULT);
        });
    }

    ~LibuvReactorAdapter ()
    {
        Task stop;
        stop.ctx = this;
        stop.fn = [] (TaskBase* base) {
            auto* self = static_cast<LibuvReactorAdapter*> (base->ctx);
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
        _watches.clear ();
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

    Watch* watch (int fd, bool read, bool write, ReadyCallback cb, void* ctx)
    {
        auto watch = std::make_unique<Watch> ();
        watch->cb = cb;
        watch->ctx = ctx;
        watch->owner = this;
        check (uv_poll_init_socket (&_loop, &watch->poll, fd), "uv_poll_init_socket");
        watch->poll.data = watch.get ();
        _watches.push_back (std::move (watch));
        want (_watches.back ().get (), read, write);
        return _watches.back ().get ();
    }

    void want (Watch* watch, bool read, bool write)
    {
        const int events = (read ? UV_READABLE : 0) | (write ? UV_WRITABLE : 0);
        if (events == watch->events)
        {
            return;
        }
        if (events != 0)
        {
            check (uv_poll_start (&watch->poll, events, &LibuvReactorAdapter::onPoll), "uv_poll_start");
        }
        else
        {
            check (uv_poll_stop (&watch->poll), "uv_poll_stop");
        }
        watch->events = events;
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
        static_cast<LibuvReactorAdapter*> (handle->data)->_queue.drain ();
    }

    static void onPoll (uv_poll_t* handle, int status, int revents)
    {
        auto* watch = static_cast<Watch*> (handle->data);
        if (watch->owner->_stopping)
        {
            return;
        }
        uint32_t events = 0;
        if ((status < 0) || (revents & (UV_READABLE | UV_DISCONNECT)))
        {
            events |= ReadyRead;
        }
        if ((status < 0) || (revents & UV_WRITABLE))
        {
            events |= ReadyWrite;
        }
        watch->cb (watch->ctx, events);
    }

    uv_loop_t _loop{};
    uv_async_t _async{};
    TaskQueue _queue;
    bool _stopping = false;
    std::vector<std::unique_ptr<Watch>> _watches;
    LoopThread _thread;
};
