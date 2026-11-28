#pragma once

// libevent adapter. The backend is chosen at runtime by excluding every other method from the event_config.
// Thread support (evthread_use_pthreads) is required to activate events from the benchmark thread.

#include <event2/event.h>
#include <event2/event_struct.h>
#include <event2/thread.h>

#include <cstring>
#include <memory>
#include <vector>

#include <unistd.h>

#include "common/reactor.hpp"

struct LibeventStream : ReactorStream
{
    event* rev = nullptr;
    event* wev = nullptr;
    event* wdone = nullptr;
    void* owner = nullptr;
};

template <typename Derived>
class LibeventAdapterBase : public ReactorIo<LibeventAdapterBase<Derived>, LibeventStream>
{
    friend class ReactorIo<LibeventAdapterBase<Derived>, LibeventStream>;

public:
    using Stream = LibeventStream;

    struct Task : TaskBase
    {
        event ev{};
        bool bound = false;
    };

    LibeventAdapterBase ()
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

    ~LibeventAdapterBase ()
    {
        event_base_loopbreak (_base);
        _thread.join ();
        for (auto& stream : _streams)
        {
            event_free (stream->rev);
            event_free (stream->wev);
            event_free (stream->wdone);
            ::close (stream->fd);
        }
        _streams.clear ();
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
            event_assign (&task.ev, _base, -1, 0, &LibeventAdapterBase::onTask, &task);
            task.bound = true;
        }
        event_active (&task.ev, EV_TIMEOUT, 1);
        return true;
    }

    Stream* open (int fd, Proto proto)
    {
        auto stream = std::make_unique<Stream> ();
        stream->fd = fd;
        stream->proto = proto;
        stream->rev = event_new (_base, fd, EV_READ | EV_PERSIST, &LibeventAdapterBase::onRead, stream.get ());
        stream->wev = event_new (_base, fd, EV_WRITE | EV_PERSIST, &LibeventAdapterBase::onWrite, stream.get ());
        stream->wdone = event_new (_base, -1, 0, &LibeventAdapterBase::onWriteDone, stream.get ());
        stream->owner = this;
        _streams.push_back (std::move (stream));
        return _streams.back ().get ();
    }

private:
    void armRead (Stream* s)
    {
        event_add (s->rev, nullptr);
    }

    void disarmRead (Stream* s)
    {
        event_del (s->rev);
    }

    void armWrite (Stream* s)
    {
        event_add (s->wev, nullptr);
    }

    void disarmWrite (Stream* s)
    {
        event_del (s->wev);
    }

    void deferWrite (Stream* s)
    {
        event_active (s->wdone, EV_WRITE, 1);
    }

    static void onTask (evutil_socket_t, short, void* arg)
    {
        auto* task = static_cast<Task*> (arg);
        task->fn (task);
    }

    static void onRead (evutil_socket_t, short, void* arg)
    {
        auto* s = static_cast<Stream*> (arg);
        static_cast<LibeventAdapterBase*> (s->owner)->onReadable (s);
    }

    static void onWrite (evutil_socket_t, short, void* arg)
    {
        auto* s = static_cast<Stream*> (arg);
        static_cast<LibeventAdapterBase*> (s->owner)->onWritable (s);
    }

    static void onWriteDone (evutil_socket_t, short, void* arg)
    {
        auto* s = static_cast<Stream*> (arg);
        static_cast<LibeventAdapterBase*> (s->owner)->onWriteDeferred (s);
    }

    event_base* _base = nullptr;
    std::vector<std::unique_ptr<Stream>> _streams;
    LoopThread _thread;
};

struct LibeventEpollAdapter : LibeventAdapterBase<LibeventEpollAdapter>
{
    static constexpr const char* name = "libevent/epoll";
    static constexpr const char* method = "epoll";
};

struct LibeventPollAdapter : LibeventAdapterBase<LibeventPollAdapter>
{
    static constexpr const char* name = "libevent/poll";
    static constexpr const char* method = "poll";
};
