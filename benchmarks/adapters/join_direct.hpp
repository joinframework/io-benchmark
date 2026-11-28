#pragma once

// Probe adapter: drives the Join proactor directly with one persistent IoOperation per stream and direction,
// bypassing the async socket layer, to measure what that layer costs.

#include <join/clock.hpp>
#include <join/io_operation.hpp>
#include <join/proactor.hpp>

#include <atomic>
#include <memory>
#include <vector>

#include <sys/socket.h>
#include <unistd.h>

#include "common/scenarios.hpp"

template <typename Proactor>
class JoinDirectAdapterBase
{
public:
    struct Task : TaskBase
    {
        typename Proactor::InvokeHandler handler;
        bool bound = false;
    };

    struct Stream : join::CompletionHandler
    {
        JoinDirectAdapterBase* owner = nullptr;
        int fd = -1;
        join::IoOperation rop = {};
        join::IoOperation wop = {};
        IoCallback rcb = nullptr;
        void* rctx = nullptr;
        IoCallback wcb = nullptr;
        void* wctx = nullptr;

        void onComplete (join::IoOperation& op, int result) override
        {
            if (JOIN_UNLIKELY (owner->_stopping.load (std::memory_order_relaxed)))
            {
                return;
            }
            if (&op == &rop)
            {
                rcb (rctx, result);
            }
            else
            {
                wcb (wctx, result);
            }
        }

        void onCancel (join::IoOperation&, int) override
        {
        }
    };

    JoinDirectAdapterBase ()
    {
        join::Rdtsc::calibrate ();
        _thread.start ([this] {
            _proactor.run ();
        });
        while (!_proactor.isRunning ())
        {
            IO_BENCH_PAUSE ();
        }
    }

    ~JoinDirectAdapterBase ()
    {
        _stopping.store (true, std::memory_order_relaxed);
        _proactor.stop (true);
        _thread.join ();
        for (auto& stream : _streams)
        {
            close (stream->fd);
        }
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
        return _proactor.invoke (&task.handler, false) == 0;
    }

    Stream* open (int fd, Proto)
    {
        auto stream = std::make_unique<Stream> ();
        stream->owner = this;
        stream->fd = fd;
        _streams.push_back (std::move (stream));
        return _streams.back ().get ();
    }

    void read (Stream* s, char* data, size_t size, IoCallback cb, void* ctx)
    {
        s->rcb = cb;
        s->rctx = ctx;
        s->rop = join::IoOperation::makeRecv (s->fd, data, size, 0, s, false);
        if (_proactor.submit (s->rop, false) == -1)
        {
            fatal ("join direct read", join::lastError.value ());
        }
    }

    void write (Stream* s, const char* data, size_t size, IoCallback cb, void* ctx)
    {
        s->wcb = cb;
        s->wctx = ctx;
        s->wop = join::IoOperation::makeSend (s->fd, data, size, MSG_NOSIGNAL, s, false);
        if (_proactor.submit (s->wop, false) == -1)
        {
            fatal ("join direct write", join::lastError.value ());
        }
    }

    void flush () noexcept
    {
    }

private:
    Proactor _proactor;
    std::atomic<bool> _stopping{false};
    std::vector<std::unique_ptr<Stream>> _streams;
    LoopThread _thread;
};

struct JoinDirectEpollAdapter : JoinDirectAdapterBase<join::Proactor>
{
    static constexpr const char* name = "join/epoll_direct";
};
