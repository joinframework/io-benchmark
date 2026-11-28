#pragma once

// Proactor model (completion): the scenario asks the library to receive or send, the library performs the syscall
// and reports the result. On top of the shared primitives (scenarios.hpp), a proactor adapter provides:
//
//   struct Adapter
//   {
//       struct Stream;                                   // a socket driven by the loop
//       Stream* open (int fd, Proto proto);              // loop thread: adopt a connected socket, closed by the adapter
//       void read (Stream*, char*, size_t, IoCallback, void*);        // loop thread: one-shot receive
//       void write (Stream*, const char*, size_t, IoCallback, void*); // loop thread: one-shot send
//       void flush ();                                   // loop thread: submit what read () / write () queued
//   };
//
// Rules every proactor adapter follows:
//   - at most one read and one write are in flight per stream, the scenarios guarantee it;
//   - a read completes with the bytes of a single receive, a write with the bytes of a single send;
//   - completions are always delivered from the event loop, never inline from read () or write ();
//   - read () and write () may only queue the operation: the scenario calls flush () once it has issued everything
//     an action needs (end of a callback, start of a batch). Libraries without explicit submission ignore it;
//   - errors are reported as a negative errno and abort the benchmark.

#include "common/scenarios.hpp"

/// completion of a read or write: bytes transferred, or negative errno.
using IoCallback = void (*) (void* ctx, ssize_t result);

namespace proactor
{
    /**
     * Ping-pong: the shared echo client drives conns connections from the benchmark thread; the servers live on the
     * event loop, each with one read in flight, and echo every message with one write.
     */
    template <typename Adapter>
    class PingPong
    {
    public:
        /// allocate buffers, sockets and latency samples, before any memory probe.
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
                _servers[i].buf = make_buffer (size, 0);
            }
        }

        /// adopt the server sockets on the loop and arm them.
        void setup (Adapter& adapter)
        {
            _adapter = &adapter;
            run_on_loop (adapter, [this] {
                for (Server& server : _servers)
                {
                    server.stream = _adapter->open (server.fd, _proto);
                    read (server);
                }
                _adapter->flush ();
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
            typename Adapter::Stream* stream = nullptr;
            std::unique_ptr<char[]> buf;
            size_t echo = 0;
        };

        void read (Server& server)
        {
            _adapter->read (server.stream, server.buf.get (), _size, &PingPong::onRead, &server);
        }

        static void onRead (void* ctx, ssize_t result)
        {
            auto& server = *static_cast<Server*> (ctx);
            check_io (result, "server read");
            server.echo = static_cast<size_t> (result);
            server.self->_adapter->write (server.stream, server.buf.get (), server.echo, &PingPong::onWrite, &server);
            server.self->_adapter->flush ();
        }

        static void onWrite (void* ctx, ssize_t result)
        {
            auto& server = *static_cast<Server*> (ctx);
            check_full (result, server.echo, "server write");
            server.self->read (server);
            server.self->_adapter->flush ();
        }

        EchoClient _client;
        Proto _proto;
        size_t _size;
        std::vector<Server> _servers;
        Adapter* _adapter = nullptr;
    };

    /**
     * Pump: one TCP connection, the client streams chunk-byte writes (one in flight) while the server reads into a
     * chunk-byte buffer (one in flight). A batch is a fixed number of bytes received by the server.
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

        void setup (Adapter& adapter)
        {
            _adapter = &adapter;
            run_on_loop (adapter, [this] {
                _client = _adapter->open (_fds.first, Proto::Tcp);
                _server = _adapter->open (_fds.second, Proto::Tcp);
                serverRead ();
                _adapter->flush ();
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
            writeNext ();
            _adapter->flush ();
        }

        void writeNext ()
        {
            const size_t size = static_cast<size_t> (std::min<uint64_t> (_chunk, _total - _sent));
            _adapter->write (_client, _message.get (), size, &Pump::onWrite, this);
        }

        static void onWrite (void* ctx, ssize_t result)
        {
            auto& self = *static_cast<Pump*> (ctx);
            check_io (result, "client write");
            self._sent += static_cast<uint64_t> (result);
            if (self._sent < self._total)
            {
                self.writeNext ();
                self._adapter->flush ();
            }
        }

        void serverRead ()
        {
            _adapter->read (_server, _buffer.get (), _chunk, &Pump::onRead, this);
        }

        static void onRead (void* ctx, ssize_t result)
        {
            auto& self = *static_cast<Pump*> (ctx);
            check_io (result, "server read");
            self._received += static_cast<uint64_t> (result);
            self.serverRead ();
            self._adapter->flush ();
            if (self._received == self._total)
            {
                self._done.set ();
            }
        }

        size_t _chunk;
        std::unique_ptr<char[]> _message;
        std::unique_ptr<char[]> _buffer;
        FdPair _fds;
        Adapter* _adapter = nullptr;
        typename Adapter::Stream* _client = nullptr;
        typename Adapter::Stream* _server = nullptr;
        typename Adapter::Task _start;
        uint64_t _total = 0;
        uint64_t _sent = 0;
        uint64_t _received = 0;
        Done _done;
    };
}
