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

#ifndef IO_BENCH_ADAPTERS_PROACTOR_ASIO_HPP
#define IO_BENCH_ADAPTERS_PROACTOR_ASIO_HPP

// bench.
#include <common/proactor_scenarios.hpp>

// Libraries.
#include <boost/asio/executor_work_guard.hpp>
#include <boost/asio/bind_allocator.hpp>
#include <boost/asio/io_context.hpp>
#include <boost/asio/ip/tcp.hpp>
#include <boost/asio/ip/udp.hpp>
#include <boost/asio/post.hpp>

// C++.
#include <optional>
#include <cstddef>
#include <memory>
#include <vector>

namespace bench
{
    /**
     * @brief Boost.Asio proactor adapter base.
     */
    class AsioAdapterBase
    {
    public:
        /**
         * @brief posted task.
         */
        struct Task : TaskBase
        {
            alignas (std::max_align_t) unsigned char storage[64]; /**< handler storage. */
        };

        /**
         * @brief allocator of the handler of a posted task.
         */
        template <typename T>
        struct TaskAllocator
        {
            /// allocated type.
            using value_type = T;

            /**
             * @brief create instance.
             * @param owner task owning the storage.
             */
            explicit TaskAllocator (Task* owner) noexcept
            : task (owner)
            {
            }

            /**
             * @brief create instance from an allocator of another type.
             * @param other other allocator.
             */
            template <typename U>
            TaskAllocator (const TaskAllocator<U>& other) noexcept
            : task (other.task)
            {
            }

            /**
             * @brief get the storage of the task.
             * @param n number of objects.
             * @return storage of the task.
             */
            T* allocate ([[maybe_unused]] size_t n) noexcept
            {
                static_assert (sizeof (T) <= sizeof (Task::storage), "task storage too small for the handler");
                static_assert (alignof (T) <= alignof (std::max_align_t), "handler over-aligned for the task storage");
                return reinterpret_cast<T*> (task->storage);
            }

            /**
             * @brief release the storage of the task.
             * @param p storage.
             * @param n number of objects.
             */
            void deallocate ([[maybe_unused]] T* p, [[maybe_unused]] size_t n) noexcept
            {
            }

            /**
             * @brief compare two allocators.
             * @param other other allocator.
             * @return true if they share the same task.
             */
            bool operator== (const TaskAllocator& other) const noexcept
            {
                return task == other.task;
            }

            Task* task; /**< task owning the storage. */
        };

        /**
         * @brief adopted socket.
         */
        struct Stream
        {
            Proto proto;                                     /**< transport. */
            std::optional<boost::asio::ip::tcp::socket> tcp; /**< TCP socket. */
            std::optional<boost::asio::ip::udp::socket> udp; /**< UDP socket. */
            IoCallback rcb = nullptr;                        /**< read callback. */
            void* rctx = nullptr;                            /**< read callback context. */
            IoCallback wcb = nullptr;                        /**< write callback. */
            void* wctx = nullptr;                            /**< write callback context. */
        };

        /**
         * @brief create instance.
         */
        AsioAdapterBase ()
        : _ioc (1)
        , _work (boost::asio::make_work_guard (_ioc))
        {
            _thread.start ([this] {
                _ioc.run ();
            });
        }

        /**
         * @brief copy constructor.
         * @param other other object to copy.
         */
        AsioAdapterBase (const AsioAdapterBase& other) = delete;

        /**
         * @brief copy assignment operator.
         * @param other other object to copy.
         * @return current object.
         */
        AsioAdapterBase& operator= (const AsioAdapterBase& other) = delete;

        /**
         * @brief move constructor.
         * @param other other object to move.
         */
        AsioAdapterBase (AsioAdapterBase&& other) = delete;

        /**
         * @brief move assignment operator.
         * @param other other object to move.
         * @return current object.
         */
        AsioAdapterBase& operator= (AsioAdapterBase&& other) = delete;

        /**
         * @brief destroy instance.
         */
        ~AsioAdapterBase ()
        {
            _work.reset ();
            _ioc.stop ();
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
            boost::asio::post (_ioc, boost::asio::bind_allocator (TaskAllocator<void> (&task), [&task] {
                                   task.fn (&task);
                               }));
            return true;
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
            stream->proto = proto;
            if (proto == Proto::Tcp)
            {
                stream->tcp.emplace (_ioc, boost::asio::ip::tcp::v4 (), fd);
            }
            else
            {
                stream->udp.emplace (_ioc, boost::asio::ip::udp::v4 (), fd);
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
            auto handler = [s] (const boost::system::error_code& ec, size_t n) {
                s->rcb (s->rctx, ec ? -static_cast<ssize_t> (ec.value ()) : static_cast<ssize_t> (n));
            };
            if (s->proto == Proto::Tcp)
            {
                s->tcp->async_receive (boost::asio::buffer (data, size), handler);
            }
            else
            {
                s->udp->async_receive (boost::asio::buffer (data, size), handler);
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
            auto handler = [s] (const boost::system::error_code& ec, size_t n) {
                s->wcb (s->wctx, ec ? -static_cast<ssize_t> (ec.value ()) : static_cast<ssize_t> (n));
            };
            if (s->proto == Proto::Tcp)
            {
                s->tcp->async_send (boost::asio::buffer (data, size), handler);
            }
            else
            {
                s->udp->async_send (boost::asio::buffer (data, size), handler);
            }
        }

        /**
         * @brief submit the queued operations.
         */
        void flush () noexcept
        {
        }

    private:
        /// event loop.
        boost::asio::io_context _ioc;

        /// keeps the loop running.
        boost::asio::executor_work_guard<boost::asio::io_context::executor_type> _work;

        /// adopted sockets.
        std::vector<std::unique_ptr<Stream>> _streams;

        /// loop thread.
        LoopThread _thread;
    };

#ifdef BOOST_ASIO_HAS_IO_URING
    /**
     * @brief Boost.Asio io_uring proactor adapter.
     */
    struct AsioIoUringAdapter final : AsioAdapterBase
    {
        /// library and backend.
        static constexpr const char* name = "asio/io_uring";
    };
#else
    /**
     * @brief Boost.Asio epoll proactor adapter.
     */
    struct AsioEpollAdapter final : AsioAdapterBase
    {
        /// library and backend.
        static constexpr const char* name = "asio/epoll";
    };
#endif
}

#endif
