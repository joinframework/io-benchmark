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

// C++.
#include <algorithm>
#include <cstdint>
#include <memory>
#include <vector>

// C.
#include <sys/types.h>

namespace bench
{
    /// completion of a read or write: bytes transferred, or negative errno.
    using IoCallback = void (*) (void* ctx, ssize_t result);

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
             */
            PingPong (Proto proto, int conns, size_t size, size_t samples)
            : _client (proto, conns, size, samples)
            , _proto (proto)
            , _size (size)
            , _servers (_client.conns ())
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

            /// echo client.
            EchoClient _client;

            /// transport.
            Proto _proto;

            /// message size.
            size_t _size;

            /// echo servers.
            std::vector<Server> _servers;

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
    }
}

#endif
