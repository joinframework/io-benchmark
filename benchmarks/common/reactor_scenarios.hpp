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

#ifndef IO_BENCH_REACTOR_SCENARIOS_HPP
#define IO_BENCH_REACTOR_SCENARIOS_HPP

// bench.
#include <common/scenarios.hpp>
#include <common/net.hpp>

// C++.
#include <algorithm>
#include <cstdint>
#include <cerrno>
#include <chrono>
#include <memory>
#include <vector>

// C.
#include <sys/socket.h>
#include <unistd.h>

namespace bench
{
    /**
     * @brief events reported by a reactor adapter.
     */
    enum class Ready : uint32_t
    {
        None = 0,        /**< no event. */
        Read = 1L << 0,  /**< readable. */
        Write = 1L << 1, /**< writable. */
    };

    /**
     * @brief perform binary AND on Ready.
     * @param a bitset.
     * @param b other bitset.
     * @return bitset result of binary AND on Ready.
     */
    inline Ready operator& (Ready a, Ready b)
    {
        return Ready (static_cast<uint32_t> (a) & static_cast<uint32_t> (b));
    }

    /**
     * @brief perform binary OR on Ready.
     * @param a bitset.
     * @param b other bitset.
     * @return bitset result of binary OR on Ready.
     */
    inline Ready operator| (Ready a, Ready b)
    {
        return Ready (static_cast<uint32_t> (a) | static_cast<uint32_t> (b));
    }

    /**
     * @brief perform binary XOR on Ready.
     * @param a bitset.
     * @param b other bitset.
     * @return bitset result of binary XOR on Ready.
     */
    inline Ready operator^ (Ready a, Ready b)
    {
        return Ready (static_cast<uint32_t> (a) ^ static_cast<uint32_t> (b));
    }

    /**
     * @brief perform binary NOT on Ready.
     * @param a bitset.
     * @return bitset result of binary NOT on Ready.
     */
    inline Ready operator~(Ready a)
    {
        return Ready (~static_cast<uint32_t> (a));
    }

    /**
     * @brief perform binary AND assignment on Ready.
     * @param a bitset.
     * @param b other bitset.
     * @return reference to updated bitset.
     */
    inline const Ready& operator&= (Ready& a, Ready b)
    {
        return a = a & b;
    }

    /**
     * @brief perform binary OR assignment on Ready.
     * @param a bitset.
     * @param b other bitset.
     * @return reference to updated bitset.
     */
    inline const Ready& operator|= (Ready& a, Ready b)
    {
        return a = a | b;
    }

    /**
     * @brief perform binary XOR assignment on Ready.
     * @param a bitset.
     * @param b other bitset.
     * @return reference to updated bitset.
     */
    inline const Ready& operator^= (Ready& a, Ready b)
    {
        return a = a ^ b;
    }

    /// readiness notification.
    using ReadyCallback = void (*) (void* ctx, Ready events);

    namespace reactor
    {
        /**
         * @brief reactor ping-pong scenario.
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
            ~PingPong ()
            {
                for (Server& server : _servers)
                {
                    close (server.fd);
                }
            }

            /**
             * @brief watch the server sockets for reading.
             * @param adapter event loop adapter.
             */
            void setup (Adapter& adapter)
            {
                _adapter = &adapter;
                runOnLoop (adapter, [this] {
                    for (Server& server : _servers)
                    {
                        server.watch = _adapter->watch (server.fd, true, false, &PingPong::onReady, &server);
                        if (_timeout.count ())
                        {
                            server.timer = _adapter->timer (&PingPong::onTimeout, &server);
                            _adapter->arm (server.timer, _timeout);
                        }
                    }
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
                PingPong* self = nullptr;                 /**< owning scenario. */
                int fd = -1;                              /**< server socket. */
                typename Adapter::Watch* watch = nullptr; /**< adapter watch. */
                typename Adapter::Timer* timer = nullptr; /**< idle timeout. */
                std::unique_ptr<char[]> buf;              /**< echo buffer. */
            };

            /**
             * @brief echo a received message.
             * @param ctx server.
             * @param events ready events.
             */
            static void onReady (void* ctx, Ready events)
            {
                auto& server = *static_cast<Server*> (ctx);
                if ((events & Ready::Read) == Ready::None)
                {
                    return;
                }
                ssize_t n = ::recv (server.fd, server.buf.get (), server.self->_size, 0);
                if (wouldBlock (n))
                {
                    return;
                }
                checkIo (syscallResult (n), "server read");
                if (server.timer)
                {
                    server.self->_adapter->arm (server.timer, server.self->_timeout);
                }
                checkFull (syscallResult (::send (server.fd, server.buf.get (), static_cast<size_t> (n), MSG_NOSIGNAL)),
                           static_cast<size_t> (n), "server write");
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
         * @brief reactor pump scenario.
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
            ~Pump ()
            {
                close (_fds.first);
                close (_fds.second);
            }

            /**
             * @brief watch both ends.
             * @param adapter event loop adapter.
             */
            void setup (Adapter& adapter)
            {
                _adapter = &adapter;
                runOnLoop (adapter, [this] {
                    _client = _adapter->watch (_fds.first, false, false, &Pump::onClient, this);
                    _server = _adapter->watch (_fds.second, true, false, &Pump::onServer, this);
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
                _adapter->want (_client, false, true);
            }

            /**
             * @brief send chunks while the client end is writable.
             * @param ctx scenario.
             * @param events ready events.
             */
            static void onClient (void* ctx, Ready events)
            {
                auto& self = *static_cast<Pump*> (ctx);
                if ((events & Ready::Write) == Ready::None)
                {
                    return;
                }
                while (self._sent < self._total)
                {
                    const size_t size =
                        static_cast<size_t> (std::min<uint64_t> (self._chunk, self._total - self._sent));
                    ssize_t n = ::send (self._fds.first, self._message.get (), size, MSG_NOSIGNAL);
                    if (wouldBlock (n))
                    {
                        return;
                    }
                    checkIo (syscallResult (n), "client write");
                    self._sent += static_cast<uint64_t> (n);
                }
                self._adapter->want (self._client, false, false);
            }

            /**
             * @brief receive chunks while the server end is readable.
             * @param ctx scenario.
             * @param events ready events.
             */
            static void onServer (void* ctx, Ready events)
            {
                auto& self = *static_cast<Pump*> (ctx);
                if ((events & Ready::Read) == Ready::None)
                {
                    return;
                }
                for (;;)
                {
                    ssize_t n = ::recv (self._fds.second, self._buffer.get (), self._chunk, 0);
                    if (wouldBlock (n))
                    {
                        return;
                    }
                    checkIo (syscallResult (n), "server read");
                    self._received += static_cast<uint64_t> (n);
                    if (self._received == self._total)
                    {
                        self._done.set ();
                        return;
                    }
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

            /// client watch.
            typename Adapter::Watch* _client = nullptr;

            /// server watch.
            typename Adapter::Watch* _server = nullptr;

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
         * @brief reactor short-lived connection scenario.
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
            ~Churn ()
            {
                close (_listener);
            }

            /**
             * @brief watch the listening socket.
             * @param adapter event loop adapter.
             */
            void setup (Adapter& adapter)
            {
                _adapter = &adapter;
                runOnLoop (adapter, [this] {
                    _adapter->watch (_listener, true, false, &Churn::onAccept, this);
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
                Churn* self = nullptr;                    /**< owning scenario. */
                int fd = -1;                              /**< server socket. */
                typename Adapter::Watch* watch = nullptr; /**< adapter watch. */
                std::unique_ptr<char[]> buf;              /**< echo buffer. */
                Server* next = nullptr;                   /**< next free connection. */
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
             * @brief accept every pending connection.
             * @param ctx scenario.
             * @param events ready events.
             */
            static void onAccept (void* ctx, [[maybe_unused]] Ready events)
            {
                auto& self = *static_cast<Churn*> (ctx);
                for (;;)
                {
                    int fd = ::accept4 (self._listener, nullptr, nullptr, SOCK_NONBLOCK | SOCK_CLOEXEC);
                    if (wouldBlock (fd))
                    {
                        return;
                    }
                    if (fd == -1)
                    {
                        fatal ("accept4");
                    }
                    Server* server = self.acquire ();
                    server->fd = fd;
                    server->watch = self._adapter->watch (fd, true, false, &Churn::onReady, server);
                }
            }

            /**
             * @brief echo the message, then close the connection.
             * @param ctx connection.
             * @param events ready events.
             */
            static void onReady (void* ctx, [[maybe_unused]] Ready events)
            {
                auto& server = *static_cast<Server*> (ctx);
                ssize_t n = ::recv (server.fd, server.buf.get (), server.self->_size, 0);
                if (wouldBlock (n))
                {
                    return;
                }
                checkFull (syscallResult (n), server.self->_size, "server read");
                checkFull (syscallResult (::send (server.fd, server.buf.get (), static_cast<size_t> (n), MSG_NOSIGNAL)),
                           static_cast<size_t> (n), "server write");
                server.self->_adapter->unwatch (server.watch);
                close (server.fd);
                server.self->release (&server);
            }

            /// listening socket.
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
        };
    }
}

#endif
