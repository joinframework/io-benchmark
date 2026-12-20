/**
 * MIT License
 *
 * Copyright (c) 2026 Mathieu Rabine
 *
 * Permission is hereby granted, free of charge, to any person obtaining a copy
 * of this software and associated documentation files (the "Software"), to deal
 * in the Software without restriction, including without limitation the rights
 * to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
 * copies of the Software, and to permit persons to whom the Software is
 * furnished to do so, subject to the following conditions:
 *
 * The above copyright notice and this permission notice shall be included in all
 * copies or substantial portions of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
 * IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
 * AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
 * LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
 * OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
 * SOFTWARE.
 */

#ifndef IO_BENCH_ADAPTERS_PROACTOR_JOIN_HPP
#define IO_BENCH_ADAPTERS_PROACTOR_JOIN_HPP

// bench.
#include <common/proactor_scenarios.hpp>

// Libraries.
#include <join/async_datagram_socket.hpp>
#include <join/async_stream_socket.hpp>
#include <join/proactor.hpp>
#include <join/protocol.hpp>
#include <join/clock.hpp>

// C++.
#include <atomic>
#include <memory>
#include <vector>

// C.
#include <sys/socket.h>
#include <unistd.h>

namespace bench
{
    /**
     * @brief Join proactor adapter base.
     */
    template <typename Proactor>
    class JoinAdapterBase
    {
    public:
        /// TCP socket.
        using TcpSocket = join::BasicAsyncStreamSocket<join::Tcp, Proactor>;

        /// UDP socket.
        using UdpSocket = join::BasicAsyncDatagramSocket<join::Udp, Proactor>;

        /**
         * @brief posted task.
         */
        struct Task : TaskBase
        {
            typename Proactor::InvokeHandler handler; /**< bound invoke handler. */
            bool bound = false;                       /**< handler bound. */
        };

        /**
         * @brief adopted socket.
         */
        struct Stream
        {
            JoinAdapterBase* owner = nullptr; /**< owning adapter. */
            Proto proto;                      /**< transport. */
            std::unique_ptr<TcpSocket> tcp;   /**< TCP socket. */
            std::unique_ptr<UdpSocket> udp;   /**< UDP socket. */
            IoCallback rcb = nullptr;         /**< read callback. */
            void* rctx = nullptr;             /**< read callback context. */
            IoCallback wcb = nullptr;         /**< write callback. */
            void* wctx = nullptr;             /**< write callback context. */
        };

        /**
         * @brief create instance.
         */
        JoinAdapterBase ()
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

        /**
         * @brief copy constructor.
         * @param other other object to copy.
         */
        JoinAdapterBase (const JoinAdapterBase& other) = delete;

        /**
         * @brief copy assignment operator.
         * @param other other object to copy.
         * @return current object.
         */
        JoinAdapterBase& operator= (const JoinAdapterBase& other) = delete;

        /**
         * @brief move constructor.
         * @param other other object to move.
         */
        JoinAdapterBase (JoinAdapterBase&& other) = delete;

        /**
         * @brief move assignment operator.
         * @param other other object to move.
         * @return current object.
         */
        JoinAdapterBase& operator= (JoinAdapterBase&& other) = delete;

        /**
         * @brief destroy instance.
         */
        ~JoinAdapterBase ()
        {
            _stopping.store (true, std::memory_order_relaxed);
            _proactor.stop (true);
            _thread.join ();
            _streams.clear ();
        }

        /**
         * @brief get the loop thread.
         * @return loop thread.
         */
        const LoopThread& thread () const noexcept
        {
            return _thread;
        }

        /**
         * @brief post a task to the loop.
         * @param task task to post.
         * @return true if posted.
         */
        bool post (Task& task)
        {
            if (!task.bound)
            {
                task.handler = [&task] () {
                    task.fn (&task);
                    return 0;
                };
                task.bound = true;
            }
            return _proactor.invoke (&task.handler, false) == 0;
        }

        /**
         * @brief adopt a connected socket.
         * @param fd socket.
         * @param proto transport.
         * @return stream.
         */
        Stream* open (int fd, Proto proto)
        {
            auto stream = std::make_unique<Stream> ();
            stream->owner = this;
            stream->proto = proto;

            sockaddr_storage local{}, remote{};
            socklen_t localLen = sizeof (local), remoteLen = sizeof (remote);
            if (getsockname (fd, reinterpret_cast<sockaddr*> (&local), &localLen) == -1 ||
                getpeername (fd, reinterpret_cast<sockaddr*> (&remote), &remoteLen) == -1)
            {
                fatal ("getsockname");
            }

            if (proto == Proto::Tcp)
            {
                join::Tcp::Socket sock (fd, join::Tcp::Endpoint (reinterpret_cast<sockaddr*> (&remote), remoteLen));
                stream->tcp = std::make_unique<TcpSocket> (std::move (sock), _proactor);
            }
            else
            {
                close (fd);
                stream->udp = std::make_unique<UdpSocket> (_proactor);
                if (stream->udp->open (join::Udp::v4 ()) == -1 ||
                    stream->udp->bind (join::Udp::Endpoint (reinterpret_cast<sockaddr*> (&local), localLen)) == -1 ||
                    stream->udp->connect (join::Udp::Endpoint (reinterpret_cast<sockaddr*> (&remote), remoteLen)) == -1)
                {
                    fatal ("join udp socket", join::lastError.value ());
                }
            }

            _streams.push_back (std::move (stream));
            return _streams.back ().get ();
        }

        /**
         * @brief start a one-shot receive.
         * @param s stream.
         * @param data receive buffer.
         * @param size buffer size.
         * @param cb completion callback.
         * @param ctx callback context.
         */
        void read (Stream* s, char* data, size_t size, IoCallback cb, void* ctx)
        {
            s->rcb = cb;
            s->rctx = ctx;
            auto handler = [s] (const std::error_code& ec, const char*, size_t n, bool) {
                if (JOIN_UNLIKELY (s->owner->_stopping.load (std::memory_order_relaxed)))
                {
                    return;
                }
                s->rcb (s->rctx, ec ? -static_cast<ssize_t> (ec.value ()) : static_cast<ssize_t> (n));
            };
            ssize_t res = s->proto == Proto::Tcp ? s->tcp->asyncRead (handler, data, size, false)
                                                 : s->udp->asyncRead (handler, data, size, false);
            if (res == -1)
            {
                fatal ("join asyncRead", join::lastError.value ());
            }
        }

        /**
         * @brief start a one-shot send.
         * @param s stream.
         * @param data send buffer.
         * @param size bytes to send.
         * @param cb completion callback.
         * @param ctx callback context.
         */
        void write (Stream* s, const char* data, size_t size, IoCallback cb, void* ctx)
        {
            s->wcb = cb;
            s->wctx = ctx;
            auto handler = [s] (const std::error_code& ec, size_t n) {
                if (JOIN_UNLIKELY (s->owner->_stopping.load (std::memory_order_relaxed)))
                {
                    return;
                }
                s->wcb (s->wctx, ec ? -static_cast<ssize_t> (ec.value ()) : static_cast<ssize_t> (n));
            };
            ssize_t res = s->proto == Proto::Tcp ? s->tcp->asyncWrite (handler, data, size, false)
                                                 : s->udp->asyncWrite (handler, data, size, false);
            if (res == -1)
            {
                fatal ("join asyncWrite", join::lastError.value ());
            }
        }

        /**
         * @brief submit the queued operations.
         */
        void flush () noexcept
        {
            if (_proactor.flush () == -1)
            {
                fatal ("join flush", join::lastError.value ());
            }
        }

    private:
        /// event loop.
        Proactor _proactor;

        /// completions dropped.
        std::atomic<bool> _stopping{false};

        /// adopted sockets.
        std::vector<std::unique_ptr<Stream>> _streams;

        /// loop thread.
        LoopThread _thread;
    };

#ifdef JOIN_HAS_IO_URING
    /**
     * @brief Join io_uring default proactor adapter.
     */
    struct JoinIoUringDefaultAdapter final : JoinAdapterBase<join::Proactor>
    {
        /// library and backend.
        static constexpr const char* name = "join/io_uring_default";
    };

    /**
     * @brief Join io_uring hybrid proactor adapter.
     */
    struct JoinIoUringHybridAdapter final : JoinAdapterBase<join::BasicProactor<join::IoHybridPolicy>>
    {
        /// library and backend.
        static constexpr const char* name = "join/io_uring_hybrid";
    };

    /**
     * @brief SQPOLL policy with a pinned submission thread.
     */
    struct BenchSqpollPolicy : join::IoSqpollPolicy
    {
        /// CPU of the kernel submission thread.
        static constexpr uint32_t sqThreadCpu = IO_BENCH_SQPOLL_CPU;
    };

    /**
     * @brief Join io_uring SQPOLL proactor adapter.
     */
    struct JoinIoUringSqpollAdapter final : JoinAdapterBase<join::BasicProactor<BenchSqpollPolicy>>
    {
        /// library and backend.
        static constexpr const char* name = "join/io_uring_sqpoll";
    };
#else
    /**
     * @brief Join epoll proactor adapter.
     */
    struct JoinEpollAdapter final : JoinAdapterBase<join::Proactor>
    {
        /// library and backend.
        static constexpr const char* name = "join/epoll";
    };
#endif
}

#endif
