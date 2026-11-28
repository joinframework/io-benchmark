#pragma once

// ACE proactor adapter: ACE_Proactor with its default Linux implementation (POSIX AIO, ACE_POSIX_SIG_Proactor), one
// ACE_Handler per socket and the caller's buffers wrapped in place in ACE_Message_Block. POSIX AIO performs blocking
// syscalls on its own threads, so the adopted sockets are switched back to blocking mode. ACE has no cross-thread post
// of its own: tasks are posted as zero-delay timers.

#include <ace/Asynch_IO.h>
#include <ace/INET_Addr.h>
#include <ace/Init_ACE.h>
#include <ace/Message_Block.h>
#include <ace/Proactor.h>

#include <atomic>
#include <memory>
#include <vector>

#include <aio.h>
#include <fcntl.h>
#include <sys/socket.h>
#include <unistd.h>

#include "common/proactor_scenarios.hpp"

/// ACE::init () once per process: ACE does not survive ACE::fini () followed by ACE::init (). glibc runs POSIX AIO on
/// 20 threads by default, and every pending read on a blocking socket holds one: raise it so that 128 connections
/// with a read in flight each still leave threads for the writes.
struct AceProactorInit
{
    AceProactorInit ()
    {
        static const int initialized = [] () {
            aioinit config{};
            config.aio_threads = 1024;
            config.aio_num = 1024;
            config.aio_idle_time = 1;
            aio_init (&config);
            return ACE::init ();
        }();
        static_cast<void> (initialized);
    }
};

class AceProactorAdapter
{
public:
    static constexpr const char* name = "ace/posix_aio";

    struct Task : TaskBase, ACE_Handler
    {
        void handle_time_out (const ACE_Time_Value&, const void*) override
        {
            fn (this);
        }
    };

    struct Stream : ACE_Handler
    {
        AceProactorAdapter* owner = nullptr;
        Proto proto = Proto::Tcp;
        int fd = -1;
        ACE_INET_Addr peer;
        ACE_Asynch_Read_Stream readStream;
        ACE_Asynch_Write_Stream writeStream;
        ACE_Asynch_Read_Dgram readDgram;
        ACE_Asynch_Write_Dgram writeDgram;
        ACE_Message_Block rmb;
        ACE_Message_Block wmb;
        IoCallback rcb = nullptr;
        void* rctx = nullptr;
        IoCallback wcb = nullptr;
        void* wctx = nullptr;

        void handle_read_stream (const ACE_Asynch_Read_Stream::Result& result) override
        {
            complete (rcb, rctx, result.success (), result.bytes_transferred (), result.error ());
        }

        void handle_write_stream (const ACE_Asynch_Write_Stream::Result& result) override
        {
            complete (wcb, wctx, result.success (), result.bytes_transferred (), result.error ());
        }

        void handle_read_dgram (const ACE_Asynch_Read_Dgram::Result& result) override
        {
            complete (rcb, rctx, result.success (), result.bytes_transferred (), result.error ());
        }

        void handle_write_dgram (const ACE_Asynch_Write_Dgram::Result& result) override
        {
            complete (wcb, wctx, result.success (), result.bytes_transferred (), result.error ());
        }

        void complete (IoCallback cb, void* ctx, int success, size_t bytes, unsigned long error)
        {
            if (owner->_stopping.load (std::memory_order_relaxed))
            {
                return;
            }
            cb (ctx, success ? static_cast<ssize_t> (bytes) : -static_cast<ssize_t> (error));
        }
    };

    AceProactorAdapter ()
    {
        _thread.start ([this] {
            _proactor.proactor_run_event_loop ();
        });
    }

    ~AceProactorAdapter ()
    {
        _stopping.store (true, std::memory_order_relaxed);
        // a blocking read stays in flight on an AIO thread: shut the sockets down so that it returns.
        for (auto& stream : _streams)
        {
            ::shutdown (stream->fd, SHUT_RDWR);
        }
        _proactor.proactor_end_event_loop ();
        _thread.join ();
        for (auto& stream : _streams)
        {
            ::close (stream->fd);
        }
        _streams.clear ();
    }

    const LoopThread& thread () const noexcept
    {
        return _thread;
    }

    bool post (Task& task)
    {
        return _proactor.schedule_timer (task, nullptr, ACE_Time_Value::zero) != -1;
    }

    Stream* open (int fd, Proto proto)
    {
        auto stream = std::make_unique<Stream> ();
        stream->owner = this;
        stream->proto = proto;
        stream->fd = fd;
        int flags = fcntl (fd, F_GETFL);
        if (flags == -1 || fcntl (fd, F_SETFL, flags & ~O_NONBLOCK) == -1)
        {
            fatal ("fcntl");
        }
        int err = 0;
        if (proto == Proto::Tcp)
        {
            err = stream->readStream.open (*stream, fd, nullptr, &_proactor) |
                  stream->writeStream.open (*stream, fd, nullptr, &_proactor);
        }
        else
        {
            sockaddr_in addr{};
            socklen_t len = sizeof (addr);
            if (getpeername (fd, reinterpret_cast<sockaddr*> (&addr), &len) == -1)
            {
                fatal ("getpeername");
            }
            stream->peer.set (&addr, static_cast<int> (len));
            err = stream->readDgram.open (*stream, fd, nullptr, &_proactor) |
                  stream->writeDgram.open (*stream, fd, nullptr, &_proactor);
        }
        if (err != 0)
        {
            fatal ("ace asynch open");
        }
        _streams.push_back (std::move (stream));
        return _streams.back ().get ();
    }

    void read (Stream* s, char* data, size_t size, IoCallback cb, void* ctx)
    {
        s->rcb = cb;
        s->rctx = ctx;
        s->rmb.init (data, size);
        int err = 0;
        if (s->proto == Proto::Tcp)
        {
            err = s->readStream.read (s->rmb, size);
        }
        else
        {
            size_t received = 0;
            err = s->readDgram.recv (&s->rmb, received, 0) == -1 ? -1 : 0;
        }
        if (err == -1)
        {
            fatal ("ace read");
        }
    }

    void write (Stream* s, const char* data, size_t size, IoCallback cb, void* ctx)
    {
        s->wcb = cb;
        s->wctx = ctx;
        s->wmb.init (data, size);
        s->wmb.wr_ptr (size);
        int err = 0;
        if (s->proto == Proto::Tcp)
        {
            err = s->writeStream.write (s->wmb, size);
        }
        else
        {
            size_t sent = 0;
            err = s->writeDgram.send (&s->wmb, sent, 0, s->peer) == -1 ? -1 : 0;
        }
        if (err == -1)
        {
            fatal ("ace write");
        }
    }

    /// submission is done by the AIO calls themselves: nothing to flush.
    void flush () noexcept
    {
    }

private:
    AceProactorInit _init;
    ACE_Proactor _proactor;
    std::atomic<bool> _stopping{false};
    std::vector<std::unique_ptr<Stream>> _streams;
    LoopThread _thread;
};
