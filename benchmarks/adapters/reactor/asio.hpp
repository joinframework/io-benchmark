#pragma once

// Boost.Asio reactor adapter: readiness through async_wait on a posix::stream_descriptor, re-armed after every
// notification while the events are still wanted. The backend is chosen at compile time: epoll by default, io_uring
// when the target defines BOOST_ASIO_HAS_IO_URING and BOOST_ASIO_DISABLE_EPOLL (see benchmarks/CMakeLists.txt).

#include <boost/asio/executor_work_guard.hpp>
#include <boost/asio/io_context.hpp>
#include <boost/asio/posix/stream_descriptor.hpp>
#include <boost/asio/post.hpp>

#include <atomic>
#include <memory>
#include <optional>
#include <vector>

#include "common/reactor_scenarios.hpp"

class AsioReactorBase
{
public:
    struct Task : TaskBase
    {
    };

    struct Watch
    {
        AsioReactorBase* owner = nullptr;
        std::optional<boost::asio::posix::stream_descriptor> descriptor;
        ReadyCallback cb = nullptr;
        void* ctx = nullptr;
        bool read = false;
        bool write = false;
        bool readArmed = false;
        bool writeArmed = false;
    };

    AsioReactorBase ()
    : _ioc (1)  // a single thread runs the io_context.
    , _work (boost::asio::make_work_guard (_ioc))
    {
        _thread.start ([this] {
            _ioc.run ();
        });
    }

    ~AsioReactorBase ()
    {
        _stopping.store (true, std::memory_order_relaxed);
        _work.reset ();
        _ioc.stop ();
        _thread.join ();
        for (auto& watch : _watches)
        {
            // the descriptor belongs to the scenario.
            watch->descriptor->release ();
        }
        _watches.clear ();
    }

    const LoopThread& thread () const noexcept
    {
        return _thread;
    }

    bool post (Task& task)
    {
        boost::asio::post (_ioc, [&task] {
            task.fn (&task);
        });
        return true;
    }

    Watch* watch (int fd, bool read, bool write, ReadyCallback cb, void* ctx)
    {
        auto watch = std::make_unique<Watch> ();
        watch->owner = this;
        watch->descriptor.emplace (_ioc, fd);
        watch->cb = cb;
        watch->ctx = ctx;
        _watches.push_back (std::move (watch));
        want (_watches.back ().get (), read, write);
        return _watches.back ().get ();
    }

    void want (Watch* watch, bool read, bool write)
    {
        watch->read = read;
        watch->write = write;
        arm (watch);
    }

private:
    static void arm (Watch* watch)
    {
        using Base = boost::asio::posix::descriptor_base;
        if (watch->read && !watch->readArmed)
        {
            watch->readArmed = true;
            watch->descriptor->async_wait (Base::wait_read, [watch] (const boost::system::error_code& ec) {
                watch->readArmed = false;
                if (ec || watch->owner->_stopping.load (std::memory_order_relaxed))
                {
                    return;
                }
                if (watch->read)
                {
                    watch->cb (watch->ctx, ReadyRead);
                }
                arm (watch);
            });
        }
        if (watch->write && !watch->writeArmed)
        {
            watch->writeArmed = true;
            watch->descriptor->async_wait (Base::wait_write, [watch] (const boost::system::error_code& ec) {
                watch->writeArmed = false;
                if (ec || watch->owner->_stopping.load (std::memory_order_relaxed))
                {
                    return;
                }
                if (watch->write)
                {
                    watch->cb (watch->ctx, ReadyWrite);
                }
                arm (watch);
            });
        }
    }

    boost::asio::io_context _ioc;
    boost::asio::executor_work_guard<boost::asio::io_context::executor_type> _work;
    std::atomic<bool> _stopping{false};
    std::vector<std::unique_ptr<Watch>> _watches;
    LoopThread _thread;
};

#ifdef BOOST_ASIO_HAS_IO_URING
struct AsioIoUringAdapter : AsioReactorBase
{
    static constexpr const char* name = "asio/io_uring";
};
#else
struct AsioEpollAdapter : AsioReactorBase
{
    static constexpr const char* name = "asio/epoll";
};
#endif
