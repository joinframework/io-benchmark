#pragma once

// Reactor model (readiness): the library only reports that a descriptor is readable or writable, the scenario
// performs the syscalls itself, with the same code for every library. On top of the shared primitives
// (scenarios.hpp), a reactor adapter provides:
//
//   struct Adapter
//   {
//       struct Watch;                                    // a descriptor watched by the loop
//       Watch* watch (int fd, bool read, bool write, ReadyCallback, void*); // loop thread: watch fd, not owned
//       void want (Watch*, bool read, bool write);       // loop thread: change the events watched
//   };
//
// Rules every reactor adapter follows:
//   - notifications are level-triggered: a descriptor still ready is reported again at the next loop iteration;
//   - an error or hang-up is reported as both readable and writable, so that the syscall reports it;
//   - the descriptors belong to the scenario, which closes them after the adapter is destroyed.

#include "common/scenarios.hpp"

/// events reported by a reactor adapter.
enum Ready : uint32_t
{
    ReadyRead = 1,
    ReadyWrite = 2,
};

/// readiness notification: Ready flags.
using ReadyCallback = void (*) (void* ctx, uint32_t events);

namespace reactor
{
    /**
     * Ping-pong: the shared echo client drives conns connections from the benchmark thread; the servers live on the
     * event loop, watched for reading, and echo every message as soon as it is received.
     */
    template <typename Adapter>
    class PingPong
    {
    public:
        /// allocate buffers, sockets and latency samples, before any memory probe.
        PingPong (Proto proto, int conns, size_t size, size_t samples)
        : _client (proto, conns, size, samples)
        , _size (size)
        , _servers (_client.conns ())
        {
            for (size_t i = 0; i < _servers.size (); ++i)
            {
                _servers[i].self = this;
                _servers[i].fd = _client.server (i);
                _servers[i].buf = make_buffer (size, 0);
            }
        }

        PingPong (const PingPong&) = delete;
        PingPong& operator= (const PingPong&) = delete;

        /// close the server ends, after the adapter has stopped watching them.
        ~PingPong ()
        {
            for (Server& server : _servers)
            {
                close (server.fd);
            }
        }

        /// watch the server sockets for reading.
        void setup (Adapter& adapter)
        {
            _adapter = &adapter;
            run_on_loop (adapter, [this] {
                for (Server& server : _servers)
                {
                    server.watch = _adapter->watch (server.fd, true, false, &PingPong::onReady, &server);
                }
            });
        }

        /// run perConn round trips on every connection, from the benchmark thread.
        void run (uint64_t perConn)
        {
            _client.run (perConn);
        }

        /// forget the samples recorded so far.
        void clearLatencies () noexcept
        {
            _client.clearLatencies ();
        }

        /// round-trip latencies recorded since the last clear, in nanoseconds.
        std::vector<uint32_t>& latencies () noexcept
        {
            return _client.latencies ();
        }

    private:
        struct Server
        {
            PingPong* self = nullptr;
            int fd = -1;
            typename Adapter::Watch* watch = nullptr;
            std::unique_ptr<char[]> buf;
        };

        static void onReady (void* ctx, uint32_t events)
        {
            auto& server = *static_cast<Server*> (ctx);
            if (!(events & ReadyRead))
            {
                return;
            }
            ssize_t n = ::recv (server.fd, server.buf.get (), server.self->_size, 0);
            if (would_block (n))
            {
                return;
            }
            check_io (syscall_result (n), "server read");
            check_full (syscall_result (::send (server.fd, server.buf.get (), static_cast<size_t> (n), MSG_NOSIGNAL)),
                        static_cast<size_t> (n), "server write");
        }

        EchoClient _client;
        size_t _size;
        std::vector<Server> _servers;
        Adapter* _adapter = nullptr;
    };

    /**
     * Pump: one TCP connection, both ends on the event loop. While the client end is writable, the client sends
     * chunk-byte writes until the socket is full or the batch is sent; while the server end is readable, the server
     * reads chunk-byte buffers until it is drained. A batch is a fixed number of bytes received by the server.
     */
    template <typename Adapter>
    class Pump
    {
    public:
        explicit Pump (size_t chunk)
        : _chunk (chunk)
        , _message (make_buffer (chunk, 'p'))
        , _buffer (make_buffer (chunk, 0))
        , _fds (tcp_pair ())
        {
            _start.ctx = this;
            _start.fn = [] (TaskBase* base) {
                static_cast<Pump*> (base->ctx)->start ();
            };
        }

        Pump (const Pump&) = delete;
        Pump& operator= (const Pump&) = delete;

        /// close both ends, after the adapter has stopped watching them.
        ~Pump ()
        {
            close (_fds.first);
            close (_fds.second);
        }

        void setup (Adapter& adapter)
        {
            _adapter = &adapter;
            run_on_loop (adapter, [this] {
                _client = _adapter->watch (_fds.first, false, false, &Pump::onClient, this);
                _server = _adapter->watch (_fds.second, true, false, &Pump::onServer, this);
            });
        }

        /// stream bytes from the client to the server.
        void run (uint64_t bytes)
        {
            _total = bytes;
            _done.reset ();
            post_retry (*_adapter, _start);
            _done.wait ();
        }

    private:
        void start ()
        {
            _sent = 0;
            _received = 0;
            _adapter->want (_client, false, true);
        }

        static void onClient (void* ctx, uint32_t events)
        {
            auto& self = *static_cast<Pump*> (ctx);
            if (!(events & ReadyWrite))
            {
                return;
            }
            while (self._sent < self._total)
            {
                const size_t size = static_cast<size_t> (std::min<uint64_t> (self._chunk, self._total - self._sent));
                ssize_t n = ::send (self._fds.first, self._message.get (), size, MSG_NOSIGNAL);
                if (would_block (n))
                {
                    return;
                }
                check_io (syscall_result (n), "client write");
                self._sent += static_cast<uint64_t> (n);
            }
            self._adapter->want (self._client, false, false);
        }

        static void onServer (void* ctx, uint32_t events)
        {
            auto& self = *static_cast<Pump*> (ctx);
            if (!(events & ReadyRead))
            {
                return;
            }
            for (;;)
            {
                ssize_t n = ::recv (self._fds.second, self._buffer.get (), self._chunk, 0);
                if (would_block (n))
                {
                    return;
                }
                check_io (syscall_result (n), "server read");
                self._received += static_cast<uint64_t> (n);
                if (self._received == self._total)
                {
                    self._done.set ();
                    return;
                }
            }
        }

        size_t _chunk;
        std::unique_ptr<char[]> _message;
        std::unique_ptr<char[]> _buffer;
        FdPair _fds;
        Adapter* _adapter = nullptr;
        typename Adapter::Watch* _client = nullptr;
        typename Adapter::Watch* _server = nullptr;
        typename Adapter::Task _start;
        uint64_t _total = 0;
        uint64_t _sent = 0;
        uint64_t _received = 0;
        Done _done;
    };
}
