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
#include <boost/asio/random_access_file.hpp>
#include <boost/asio/steady_timer.hpp>
#include <boost/asio/io_context.hpp>
#include <boost/asio/ip/tcp.hpp>
#include <boost/asio/ip/udp.hpp>
#include <boost/asio/post.hpp>

// C++.
#include <optional>
#include <cstddef>
#include <cstdint>
#include <cerrno>
#include <memory>
#include <vector>
#include <chrono>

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
            Stream* next = nullptr;                          /**< next free stream. */
        };

#if defined(BOOST_ASIO_HAS_FILE)
        /**
         * @brief adopted regular file.
         */
        struct File
        {
            std::optional<boost::asio::random_access_file> file; /**< Asio file. */
            IoCallback cb = nullptr;                             /**< read callback. */
            void* ctx = nullptr;                                 /**< read callback context. */
        };
#endif

        /**
         * @brief adopted listening socket.
         */
        struct Listener
        {
            std::optional<boost::asio::ip::tcp::acceptor> acceptor; /**< Asio acceptor. */
            AcceptCallback<Stream> cb = nullptr;                    /**< accept callback. */
            void* ctx = nullptr;                                    /**< callback context. */
            Stream* peer = nullptr;                                 /**< stream being accepted. */
            alignas (std::max_align_t) unsigned char storage[256];  /**< accept handler storage. */
        };

        /**
         * @brief allocator of the accept handler of a listener.
         */
        template <typename T>
        struct ListenerAllocator
        {
            /// allocated type.
            using value_type = T;

            /**
             * @brief create instance.
             * @param owner listener owning the storage.
             */
            explicit ListenerAllocator (Listener* owner) noexcept
            : listener (owner)
            {
            }

            /**
             * @brief create instance from an allocator of another type.
             * @param other other allocator.
             */
            template <typename U>
            ListenerAllocator (const ListenerAllocator<U>& other) noexcept
            : listener (other.listener)
            {
            }

            /**
             * @brief get the storage of the listener.
             * @param n number of objects.
             * @return storage of the listener.
             */
            T* allocate ([[maybe_unused]] size_t n) noexcept
            {
                static_assert (sizeof (T) <= sizeof (Listener::storage), "listener storage too small for the handler");
                static_assert (alignof (T) <= alignof (std::max_align_t),
                               "handler over-aligned for the listener storage");
                return reinterpret_cast<T*> (listener->storage);
            }

            /**
             * @brief release the storage of the listener.
             * @param p storage.
             * @param n number of objects.
             */
            void deallocate ([[maybe_unused]] T* p, [[maybe_unused]] size_t n) noexcept
            {
            }

            /**
             * @brief compare two allocators.
             * @param other other allocator.
             * @return true if they share the same listener.
             */
            bool operator== (const ListenerAllocator& other) const noexcept
            {
                return listener == other.listener;
            }

            Listener* listener; /**< listener owning the storage. */
        };

        /**
         * @brief timer.
         */
        struct Timer
        {
            std::optional<boost::asio::steady_timer> timer; /**< Asio timer. */
            TimerCallback cb = nullptr;                     /**< expiry callback. */
            void* ctx = nullptr;                            /**< callback context. */
            AsioAdapterBase* owner = nullptr;               /**< owning adapter. */
            uint64_t generation = 0;                        /**< arming generation. */
        };

        /**
         * @brief storage of a wait handler.
         */
        struct WaitBlock
        {
            alignas (std::max_align_t) unsigned char storage[192]; /**< handler storage. */
            WaitBlock* next = nullptr;                             /**< next free block. */
        };

        /**
         * @brief allocator of the wait handler of a timer.
         */
        template <typename T>
        struct TimerAllocator
        {
            /// allocated type.
            using value_type = T;

            /**
             * @brief create instance.
             * @param owner timer owning the storage.
             */
            explicit TimerAllocator (Timer* owner) noexcept
            : timer (owner)
            {
            }

            /**
             * @brief create instance from an allocator of another type.
             * @param other other allocator.
             */
            template <typename U>
            TimerAllocator (const TimerAllocator<U>& other) noexcept
            : timer (other.timer)
            {
            }

            /**
             * @brief get a free wait block of the adapter.
             * @param n number of objects.
             * @return free wait block.
             */
            T* allocate ([[maybe_unused]] size_t n)
            {
                static_assert (sizeof (T) <= sizeof (WaitBlock::storage), "wait block too small for the handler");
                static_assert (alignof (T) <= alignof (std::max_align_t), "handler over-aligned for the wait block");
                return reinterpret_cast<T*> (timer->owner->acquireWaitBlock ()->storage);
            }

            /**
             * @brief give a wait block back to the adapter.
             * @param p storage.
             * @param n number of objects.
             */
            void deallocate (T* p, [[maybe_unused]] size_t n) noexcept
            {
                timer->owner->releaseWaitBlock (reinterpret_cast<WaitBlock*> (p));
            }

            /**
             * @brief compare two allocators.
             * @param other other allocator.
             * @return true if they share the same timer.
             */
            bool operator== (const TimerAllocator& other) const noexcept
            {
                return timer == other.timer;
            }

            Timer* timer; /**< timer owning the storage. */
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
            for (auto& timer : _timers)
            {
                timer->timer.reset ();
            }
            for (auto& listener : _listeners)
            {
                listener->acceptor.reset ();
            }
#if defined(BOOST_ASIO_HAS_FILE)
            _files.clear ();
#endif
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

#if defined(BOOST_ASIO_HAS_FILE)
        /**
         * @brief adopt a regular file.
         * @param fd file descriptor, closed by the adapter.
         * @return file.
         */
        File* file (int fd)
        {
            auto file = std::make_unique<File> ();
            file->file.emplace (_ioc, fd);
            _files.push_back (std::move (file));
            return _files.back ().get ();
        }

        /**
         * @brief read a file at an offset.
         * @param f file.
         * @param data destination buffer.
         * @param size bytes to read.
         * @param offset file offset.
         * @param cb read callback.
         * @param ctx callback context.
         */
        void read (File* f, char* data, size_t size, uint64_t offset, IoCallback cb, void* ctx)
        {
            f->cb = cb;
            f->ctx = ctx;
            f->file->async_read_some_at (
                offset, boost::asio::buffer (data, size), [f] (const boost::system::error_code& ec, size_t n) {
                    f->cb (f->ctx, ec ? -static_cast<ssize_t> (ec.value ()) : static_cast<ssize_t> (n));
                });
        }
#endif

        /**
         * @brief adopt a listening socket.
         * @param fd listening socket, closed by the adapter.
         * @return listener.
         */
        Listener* listen (int fd)
        {
            auto listener = std::make_unique<Listener> ();
            listener->acceptor.emplace (_ioc, boost::asio::ip::tcp::v4 (), fd);
            _listeners.push_back (std::move (listener));
            return _listeners.back ().get ();
        }

        /**
         * @brief accept one connection.
         * @param listener listener.
         * @param cb accept callback.
         * @param ctx callback context.
         */
        void accept (Listener* listener, AcceptCallback<Stream> cb, void* ctx)
        {
            Stream* stream = _free;
            if (stream != nullptr)
            {
                _free = stream->next;
            }
            else
            {
                _streams.push_back (std::make_unique<Stream> ());
                stream = _streams.back ().get ();
            }
            stream->proto = Proto::Tcp;
            stream->tcp.emplace (_ioc);
            listener->cb = cb;
            listener->ctx = ctx;
            listener->peer = stream;
            listener->acceptor->async_accept (
                *stream->tcp, boost::asio::bind_allocator (
                                  ListenerAllocator<void> (listener), [listener] (const boost::system::error_code& ec) {
                                      listener->cb (listener->ctx, ec ? nullptr : listener->peer,
                                                    ec ? -ec.value () : 0);
                                  }));
        }

        /**
         * @brief close an accepted stream.
         * @param s stream.
         */
        void close (Stream* s)
        {
            s->tcp.reset ();
            s->next = _free;
            _free = s;
        }

        /**
         * @brief create a timer.
         * @param cb expiry callback.
         * @param ctx callback context.
         * @return timer.
         */
        Timer* timer (TimerCallback cb, void* ctx)
        {
            auto timer = std::make_unique<Timer> ();
            timer->timer.emplace (_ioc);
            timer->cb = cb;
            timer->ctx = ctx;
            timer->owner = this;
            _timers.push_back (std::move (timer));
            return _timers.back ().get ();
        }

        /**
         * @brief arm a timer, replacing its pending expiry.
         * @param timer timer.
         * @param delay delay before expiry.
         */
        void arm (Timer* timer, std::chrono::nanoseconds delay)
        {
            const uint64_t generation = ++timer->generation;
            timer->timer->expires_after (delay);
            timer->timer->async_wait (boost::asio::bind_allocator (
                TimerAllocator<void> (timer), [timer, generation] (const boost::system::error_code& ec) {
                    if (!ec && timer->generation == generation)
                    {
                        timer->cb (timer->ctx);
                    }
                }));
        }

        /**
         * @brief cancel a timer.
         * @param timer timer.
         */
        void cancel (Timer* timer)
        {
            ++timer->generation;
            timer->timer->cancel ();
        }

    private:
        /**
         * @brief take a free wait block, or create one.
         * @return wait block.
         */
        WaitBlock* acquireWaitBlock ()
        {
            if (_freeWaitBlocks == nullptr)
            {
                _waitBlocks.push_back (std::make_unique<WaitBlock> ());
                return _waitBlocks.back ().get ();
            }
            WaitBlock* block = _freeWaitBlocks;
            _freeWaitBlocks = block->next;
            return block;
        }

        /**
         * @brief give a wait block back.
         * @param block wait block.
         */
        void releaseWaitBlock (WaitBlock* block) noexcept
        {
            block->next = _freeWaitBlocks;
            _freeWaitBlocks = block;
        }

        /// wait handler storage.
        std::vector<std::unique_ptr<WaitBlock>> _waitBlocks;

        /// free wait blocks.
        WaitBlock* _freeWaitBlocks = nullptr;

        /// timers.
        std::vector<std::unique_ptr<Timer>> _timers;

        /// listeners.
        std::vector<std::unique_ptr<Listener>> _listeners;

        /// event loop.
        boost::asio::io_context _ioc;

        /// keeps the loop running.
        boost::asio::executor_work_guard<boost::asio::io_context::executor_type> _work;

        /// adopted sockets.
        std::vector<std::unique_ptr<Stream>> _streams;

        /// free streams.
        Stream* _free = nullptr;

#if defined(BOOST_ASIO_HAS_FILE)
        /// files.
        std::vector<std::unique_ptr<File>> _files;
#endif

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
