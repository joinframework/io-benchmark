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

#ifndef IO_BENCH_PROACTOR_SCENARIOS_HPP
#define IO_BENCH_PROACTOR_SCENARIOS_HPP

// bench.
#include <common/scenarios.hpp>
#include <common/file.hpp>
#include <common/net.hpp>

// C++.
#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <cerrno>
#include <chrono>
#include <memory>
#include <vector>

// C.
#include <sys/types.h>
#include <unistd.h>
#include <fcntl.h>

namespace bench
{
    /// completion of a read or write: bytes transferred, or negative errno.
    using IoCallback = void (*) (void* ctx, ssize_t result);

    /// completion of an accept: accepted stream, or negative errno.
    template <typename Stream>
    using AcceptCallback = void (*) (void* ctx, Stream* stream, int result);

    namespace proactor
    {
        /**
         * @brief proactor ping-pong scenario.
         */
        template <typename Adapter>
        class PingPong final
        {
        public:
            /**
             * @brief create instance.
             * @param proto transport.
             * @param conns number of connections.
             * @param size message size.
             * @param samples latency samples to reserve.
             * @param timeout idle timeout re-armed by every message, zero for none.
             */
            PingPong (Proto proto, int conns, size_t size, size_t samples,
                      std::chrono::nanoseconds timeout = std::chrono::nanoseconds::zero ())
            : _client (proto, conns, size, samples)
            , _proto (proto)
            , _size (size)
            , _servers (_client.conns ())
            , _timeout (timeout)
            {
                for (size_t i = 0; i < _servers.size (); ++i)
                {
                    _servers[i].self = this;
                    _servers[i].fd = _client.server (i);
                    _servers[i].buf = makeBuffer (size, 0);
                }
            }

            /**
             * @brief copy constructor.
             * @param other other object to copy.
             */
            PingPong (const PingPong& other) = delete;

            /**
             * @brief copy assignment operator.
             * @param other other object to copy.
             * @return current object.
             */
            PingPong& operator= (const PingPong& other) = delete;

            /**
             * @brief move constructor.
             * @param other other object to move.
             */
            PingPong (PingPong&& other) = delete;

            /**
             * @brief move assignment operator.
             * @param other other object to move.
             * @return current object.
             */
            PingPong& operator= (PingPong&& other) = delete;

            /**
             * @brief destroy instance.
             */
            ~PingPong () = default;

            /**
             * @brief adopt the server sockets and arm them.
             * @param adapter event loop adapter.
             */
            void setup (Adapter& adapter)
            {
                _adapter = &adapter;
                runOnLoop (adapter, [this] {
                    for (Server& server : _servers)
                    {
                        server.stream = _adapter->open (server.fd, _proto);
                        if (_timeout.count ())
                        {
                            server.timer = _adapter->timer (&PingPong::onTimeout, &server);
                            _adapter->arm (server.timer, _timeout);
                        }
                        read (server);
                    }
                    _adapter->flush ();
                });
            }

            /**
             * @brief run round trips on every connection.
             * @param perConn round trips per connection.
             */
            void run (uint64_t perConn)
            {
                _client.run (perConn);
            }

            /**
             * @brief forget the recorded latencies.
             */
            void clearLatencies () noexcept
            {
                _client.clearLatencies ();
            }

            /**
             * @brief get the recorded latencies.
             * @return round-trip latencies in nanoseconds.
             */
            std::vector<uint32_t>& latencies () noexcept
            {
                return _client.latencies ();
            }

        private:
            /**
             * @brief echo server.
             */
            struct Server
            {
                PingPong* self = nullptr;                   /**< owning scenario. */
                int fd = -1;                                /**< server socket. */
                typename Adapter::Stream* stream = nullptr; /**< adapter stream. */
                typename Adapter::Timer* timer = nullptr;   /**< idle timeout. */
                std::unique_ptr<char[]> buf;                /**< echo buffer. */
                size_t echo = 0;                            /**< bytes to echo. */
            };

            /**
             * @brief issue a read.
             * @param server echo server.
             */
            void read (Server& server)
            {
                _adapter->read (server.stream, server.buf.get (), _size, &PingPong::onRead, &server);
            }

            /**
             * @brief echo a received message.
             * @param ctx server.
             * @param result bytes received or negative errno.
             */
            static void onRead (void* ctx, ssize_t result)
            {
                auto& server = *static_cast<Server*> (ctx);
                checkIo (result, "server read");
                if (server.timer)
                {
                    server.self->_adapter->arm (server.timer, server.self->_timeout);
                }
                server.echo = static_cast<size_t> (result);
                server.self->_adapter->write (server.stream, server.buf.get (), server.echo, &PingPong::onWrite,
                                              &server);
                server.self->_adapter->flush ();
            }

            /**
             * @brief issue the next read.
             * @param ctx server.
             * @param result bytes sent or negative errno.
             */
            static void onWrite (void* ctx, ssize_t result)
            {
                auto& server = *static_cast<Server*> (ctx);
                checkFull (result, server.echo, "server write");
                server.self->read (server);
                server.self->_adapter->flush ();
            }

            /**
             * @brief abort on an idle timeout.
             * @param ctx server.
             */
            static void onTimeout ([[maybe_unused]] void* ctx)
            {
                fatal ("idle timeout", ETIMEDOUT);
            }

            /// echo client.
            EchoClient _client;

            /// transport.
            Proto _proto;

            /// message size.
            size_t _size;

            /// echo servers.
            std::vector<Server> _servers;

            /// idle timeout re-armed by every message, zero for none.
            std::chrono::nanoseconds _timeout;

            /// event loop adapter.
            Adapter* _adapter = nullptr;
        };

        /**
         * @brief proactor pump scenario.
         */
        template <typename Adapter>
        class Pump final
        {
        public:
            /**
             * @brief create instance.
             * @param chunk write size.
             */
            explicit Pump (size_t chunk)
            : _chunk (chunk)
            , _message (makeBuffer (chunk, 'p'))
            , _buffer (makeBuffer (chunk, 0))
            , _fds (tcpPair ())
            {
                _start.ctx = this;
                _start.fn = [] (TaskBase* base) {
                    static_cast<Pump*> (base->ctx)->start ();
                };
            }

            /**
             * @brief copy constructor.
             * @param other other object to copy.
             */
            Pump (const Pump& other) = delete;

            /**
             * @brief copy assignment operator.
             * @param other other object to copy.
             * @return current object.
             */
            Pump& operator= (const Pump& other) = delete;

            /**
             * @brief move constructor.
             * @param other other object to move.
             */
            Pump (Pump&& other) = delete;

            /**
             * @brief move assignment operator.
             * @param other other object to move.
             * @return current object.
             */
            Pump& operator= (Pump&& other) = delete;

            /**
             * @brief destroy instance.
             */
            ~Pump () = default;

            /**
             * @brief adopt both ends and arm the server.
             * @param adapter event loop adapter.
             */
            void setup (Adapter& adapter)
            {
                _adapter = &adapter;
                runOnLoop (adapter, [this] {
                    _client = _adapter->open (_fds.first, Proto::Tcp);
                    _server = _adapter->open (_fds.second, Proto::Tcp);
                    serverRead ();
                    _adapter->flush ();
                });
            }

            /**
             * @brief stream bytes from the client to the server.
             * @param bytes bytes to stream.
             */
            void run (uint64_t bytes)
            {
                _total = bytes;
                _done.reset ();
                postRetry (*_adapter, _start);
                _done.wait ();
            }

        private:
            /**
             * @brief start a batch.
             */
            void start ()
            {
                _sent = 0;
                _received = 0;
                writeNext ();
                _adapter->flush ();
            }

            /**
             * @brief issue the next write.
             */
            void writeNext ()
            {
                const size_t size = static_cast<size_t> (std::min<uint64_t> (_chunk, _total - _sent));
                _adapter->write (_client, _message.get (), size, &Pump::onWrite, this);
            }

            /**
             * @brief continue the batch.
             * @param ctx scenario.
             * @param result bytes sent or negative errno.
             */
            static void onWrite (void* ctx, ssize_t result)
            {
                auto& self = *static_cast<Pump*> (ctx);
                checkIo (result, "client write");
                self._sent += static_cast<uint64_t> (result);
                if (self._sent < self._total)
                {
                    self.writeNext ();
                    self._adapter->flush ();
                }
            }

            /**
             * @brief issue the next read.
             */
            void serverRead ()
            {
                _adapter->read (_server, _buffer.get (), _chunk, &Pump::onRead, this);
            }

            /**
             * @brief count received bytes.
             * @param ctx scenario.
             * @param result bytes received or negative errno.
             */
            static void onRead (void* ctx, ssize_t result)
            {
                auto& self = *static_cast<Pump*> (ctx);
                checkIo (result, "server read");
                self._received += static_cast<uint64_t> (result);
                self.serverRead ();
                self._adapter->flush ();
                if (self._received == self._total)
                {
                    self._done.set ();
                }
            }

            /// write size.
            size_t _chunk;

            /// message sent.
            std::unique_ptr<char[]> _message;

            /// receive buffer.
            std::unique_ptr<char[]> _buffer;

            /// client and server sockets.
            FdPair _fds;

            /// event loop adapter.
            Adapter* _adapter = nullptr;

            /// client stream.
            typename Adapter::Stream* _client = nullptr;

            /// server stream.
            typename Adapter::Stream* _server = nullptr;

            /// batch start task.
            typename Adapter::Task _start;

            /// bytes per batch.
            uint64_t _total = 0;

            /// bytes sent.
            uint64_t _sent = 0;

            /// bytes received.
            uint64_t _received = 0;

            /// completion flag.
            Done _done;
        };

        /**
         * @brief proactor short-lived connection scenario.
         */
        template <typename Adapter>
        class Churn final
        {
        public:
            /**
             * @brief create instance.
             * @param conns connections in flight.
             * @param size message size.
             * @param samples latency samples to reserve.
             */
            Churn (int conns, size_t size, size_t samples)
            : _listener (tcpListener ())
            , _client (details::localAddress (_listener), conns, size, samples)
            , _servers (_client.conns ())
            , _size (size)
            {
                for (Server& server : _servers)
                {
                    server.self = this;
                    server.buf = makeBuffer (size, 0);
                    release (&server);
                }
            }

            /**
             * @brief copy constructor.
             * @param other other object to copy.
             */
            Churn (const Churn& other) = delete;

            /**
             * @brief copy assignment operator.
             * @param other other object to copy.
             * @return current object.
             */
            Churn& operator= (const Churn& other) = delete;

            /**
             * @brief move constructor.
             * @param other other object to move.
             */
            Churn (Churn&& other) = delete;

            /**
             * @brief move assignment operator.
             * @param other other object to move.
             * @return current object.
             */
            Churn& operator= (Churn&& other) = delete;

            /**
             * @brief destroy instance.
             */
            ~Churn () = default;

            /**
             * @brief adopt the listening socket and start accepting.
             * @param adapter event loop adapter.
             */
            void setup (Adapter& adapter)
            {
                _adapter = &adapter;
                runOnLoop (adapter, [this] {
                    _acceptor = _adapter->listen (_listener);
                    accept ();
                    _adapter->flush ();
                });
            }

            /**
             * @brief run connections.
             * @param perConn connections per client slot.
             */
            void run (uint64_t perConn)
            {
                _client.run (perConn);
            }

            /**
             * @brief forget the recorded latencies.
             */
            void clearLatencies () noexcept
            {
                _client.clearLatencies ();
            }

            /**
             * @brief get the recorded latencies.
             * @return connection latencies in nanoseconds.
             */
            std::vector<uint32_t>& latencies () noexcept
            {
                return _client.latencies ();
            }

        private:
            /**
             * @brief accepted connection.
             */
            struct Server
            {
                Churn* self = nullptr;                      /**< owning scenario. */
                typename Adapter::Stream* stream = nullptr; /**< adapter stream. */
                std::unique_ptr<char[]> buf;                /**< echo buffer. */
                Server* next = nullptr;                     /**< next free connection. */
            };

            /**
             * @brief take a free connection.
             * @return free connection.
             */
            Server* acquire ()
            {
                Server* server = _free;
                if (server == nullptr)
                {
                    fatal ("server connections", ENOBUFS);
                }
                _free = server->next;
                return server;
            }

            /**
             * @brief give a connection back.
             * @param server connection.
             */
            void release (Server* server) noexcept
            {
                server->next = _free;
                _free = server;
            }

            /**
             * @brief issue the next accept.
             */
            void accept ()
            {
                _adapter->accept (_acceptor, &Churn::onAccept, this);
            }

            /**
             * @brief read the message of an accepted connection.
             * @param ctx scenario.
             * @param stream accepted stream.
             * @param result zero, or negative errno.
             */
            static void onAccept (void* ctx, typename Adapter::Stream* stream, int result)
            {
                auto& self = *static_cast<Churn*> (ctx);
                if (result < 0)
                {
                    fatal ("server accept", -result);
                }
                Server* server = self.acquire ();
                server->stream = stream;
                self._adapter->read (stream, server->buf.get (), self._size, &Churn::onRead, server);
                self.accept ();
                self._adapter->flush ();
            }

            /**
             * @brief echo the message.
             * @param ctx connection.
             * @param result bytes read, or negative errno.
             */
            static void onRead (void* ctx, ssize_t result)
            {
                auto& server = *static_cast<Server*> (ctx);
                checkFull (result, server.self->_size, "server read");
                server.self->_adapter->write (server.stream, server.buf.get (), static_cast<size_t> (result),
                                              &Churn::onWrite, &server);
                server.self->_adapter->flush ();
            }

            /**
             * @brief close the connection.
             * @param ctx connection.
             * @param result bytes written, or negative errno.
             */
            static void onWrite (void* ctx, ssize_t result)
            {
                auto& server = *static_cast<Server*> (ctx);
                checkFull (result, server.self->_size, "server write");
                server.self->_adapter->close (server.stream);
                server.self->release (&server);
            }

            /// listening socket, owned by the adapter once adopted.
            int _listener;

            /// connecting client.
            ChurnClient _client;

            /// connections.
            std::vector<Server> _servers;

            /// free connections.
            Server* _free = nullptr;

            /// message size.
            size_t _size;

            /// event loop adapter.
            Adapter* _adapter = nullptr;

            /// adopted listening socket.
            typename Adapter::Listener* _acceptor = nullptr;
        };

        /**
         * @brief proactor random file read scenario.
         */
        template <typename Adapter>
        class Disk final
        {
        public:
            /**
             * @brief create instance.
             * @param depth reads in flight.
             * @param direct bypass the page cache.
             * @param samples latency samples to reserve.
             */
            Disk (int depth, bool direct, size_t samples)
            : _slots (static_cast<size_t> (depth))
            , _buffers (static_cast<char*> (std::aligned_alloc (blockSize, blockSize * static_cast<size_t> (depth))))
            {
                if (!_buffers)
                {
                    fatal ("aligned_alloc", ENOMEM);
                }
                const char* path = testFilePath ();
                prepareTestFile (path);
                if (!direct)
                {
                    preloadTestFile (path);
                }
                uint64_t seed = 0x9e3779b97f4a7c15;
                for (size_t i = 0; i < _slots.size (); ++i)
                {
                    Slot& slot = _slots[i];
                    slot.self = this;
                    slot.buf = _buffers.get () + i * blockSize;
                    slot.state = seed * (i + 1);
                    slot.fd = ::open (path, O_RDONLY | O_CLOEXEC | (direct ? O_DIRECT : 0));
                    if (slot.fd == -1)
                    {
                        fatal ("open test file");
                    }
                }
                _latencies.reserve (samples);
                _start.ctx = this;
                _start.fn = [] (TaskBase* base) {
                    static_cast<Disk*> (base->ctx)->start ();
                };
            }

            /**
             * @brief copy constructor.
             * @param other other object to copy.
             */
            Disk (const Disk& other) = delete;

            /**
             * @brief copy assignment operator.
             * @param other other object to copy.
             * @return current object.
             */
            Disk& operator= (const Disk& other) = delete;

            /**
             * @brief move constructor.
             * @param other other object to move.
             */
            Disk (Disk&& other) = delete;

            /**
             * @brief move assignment operator.
             * @param other other object to move.
             * @return current object.
             */
            Disk& operator= (Disk&& other) = delete;

            /**
             * @brief destroy instance.
             */
            ~Disk () = default;

            /**
             * @brief hand the files to the adapter.
             * @param adapter event loop adapter.
             */
            void setup (Adapter& adapter)
            {
                _adapter = &adapter;
                runOnLoop (adapter, [this] {
                    for (Slot& slot : _slots)
                    {
                        slot.file = _adapter->file (slot.fd);
                    }
                });
            }

            /**
             * @brief read blocks at random offsets.
             * @param reads blocks to read.
             */
            void run (uint64_t reads)
            {
                _left = reads;
                _done.reset ();
                postRetry (*_adapter, _start);
                _done.wait ();
            }

            /**
             * @brief forget the recorded latencies.
             */
            void clearLatencies () noexcept
            {
                _latencies.clear ();
            }

            /**
             * @brief get the recorded latencies.
             * @return read latencies in nanoseconds.
             */
            std::vector<uint32_t>& latencies () noexcept
            {
                return _latencies;
            }

        private:
            /**
             * @brief release an aligned allocation.
             */
            struct AlignedFree
            {
                /**
                 * @brief release the storage.
                 * @param p storage.
                 */
                void operator() (char* p) const noexcept
                {
                    std::free (p);
                }
            };

            /**
             * @brief read slot.
             */
            struct Slot
            {
                Disk* self = nullptr;                        /**< owning scenario. */
                int fd = -1;                                 /**< file descriptor, owned by the adapter. */
                typename Adapter::File* file = nullptr;      /**< adapter file. */
                char* buf = nullptr;                         /**< block buffer. */
                uint64_t state = 0;                          /**< offset generator state. */
                std::chrono::steady_clock::time_point start; /**< issue time. */
            };

            /**
             * @brief issue the first reads.
             */
            void start ()
            {
                for (Slot& slot : _slots)
                {
                    if (_left == 0)
                    {
                        break;
                    }
                    issue (slot);
                }
                _adapter->flush ();
            }

            /**
             * @brief issue a read at a random offset.
             * @param slot read slot.
             */
            void issue (Slot& slot)
            {
                slot.state ^= slot.state >> 12;
                slot.state ^= slot.state << 25;
                slot.state ^= slot.state >> 27;
                const uint64_t block = (slot.state * 0x2545f4914f6cdd1d) % (testFileSize / blockSize);
                --_left;
                ++_inflight;
                slot.start = std::chrono::steady_clock::now ();
                _adapter->read (slot.file, slot.buf, blockSize, block * blockSize, &Disk::onRead, &slot);
            }

            /**
             * @brief record a read, then issue the next one.
             * @param ctx read slot.
             * @param result bytes read, or negative errno.
             */
            static void onRead (void* ctx, ssize_t result)
            {
                auto& slot = *static_cast<Slot*> (ctx);
                auto& self = *slot.self;
                checkFull (result, blockSize, "file read");
                if (self._latencies.size () == self._latencies.capacity ())
                {
                    fatal ("latency samples", ENOBUFS);
                }
                auto elapsed = std::chrono::steady_clock::now () - slot.start;
                self._latencies.push_back (
                    static_cast<uint32_t> (std::chrono::duration_cast<std::chrono::nanoseconds> (elapsed).count ()));
                --self._inflight;
                if (self._left)
                {
                    self.issue (slot);
                    self._adapter->flush ();
                }
                else if (self._inflight == 0)
                {
                    self._done.set ();
                }
            }

            /// read slots.
            std::vector<Slot> _slots;

            /// block buffers.
            std::unique_ptr<char, AlignedFree> _buffers;

            /// start task.
            typename Adapter::Task _start;

            /// event loop adapter.
            Adapter* _adapter = nullptr;

            /// reads left to issue.
            uint64_t _left = 0;

            /// reads in flight.
            uint64_t _inflight = 0;

            /// read latencies in nanoseconds.
            std::vector<uint32_t> _latencies;

            /// completion flag.
            Done _done;
        };
    }
}

#endif
