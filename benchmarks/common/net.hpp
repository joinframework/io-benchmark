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

#ifndef IO_BENCH_NET_HPP
#define IO_BENCH_NET_HPP

// bench.
#include <common/loop.hpp>

// C++.
#include <utility>

// C.
#include <netinet/tcp.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>
#include <fcntl.h>

namespace bench
{
    /**
     * @brief transport used by a benchmark.
     */
    enum class Proto
    {
        Tcp, /**< TCP. */
        Udp, /**< connected UDP. */
    };

    /// connected pair of non-blocking loopback sockets: client first, server second.
    using FdPair = std::pair<int, int>;

    namespace details
    {
        /**
         * @brief abort on a failed syscall.
         * @param result syscall result.
         * @param what syscall name.
         * @return syscall result.
         */
        inline int checked (int result, const char* what)
        {
            if (result == -1)
            {
                fatal (what);
            }
            return result;
        }

        /**
         * @brief make a loopback address.
         * @param port port number.
         * @return loopback address.
         */
        inline sockaddr_in loopback (uint16_t port = 0)
        {
            sockaddr_in addr{};
            addr.sin_family = AF_INET;
            addr.sin_addr.s_addr = htonl (INADDR_LOOPBACK);
            addr.sin_port = htons (port);
            return addr;
        }

        /**
         * @brief get the local address of a socket.
         * @param fd socket.
         * @return local address.
         */
        inline sockaddr_in localAddress (int fd)
        {
            sockaddr_in addr{};
            socklen_t len = sizeof (addr);
            checked (getsockname (fd, reinterpret_cast<sockaddr*> (&addr), &len), "getsockname");
            return addr;
        }

        /**
         * @brief make a descriptor non-blocking.
         * @param fd descriptor.
         */
        inline void setNonblock (int fd)
        {
            int flags = checked (fcntl (fd, F_GETFL), "fcntl");
            checked (fcntl (fd, F_SETFL, flags | O_NONBLOCK), "fcntl");
        }

        /**
         * @brief create a UDP socket bound to loopback.
         * @return socket.
         */
        inline int boundUdp ()
        {
            int fd = checked (socket (AF_INET, SOCK_DGRAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0), "socket");
            sockaddr_in addr = loopback ();
            checked (bind (fd, reinterpret_cast<sockaddr*> (&addr), sizeof (addr)), "bind");
            return fd;
        }
    }

    /**
     * @brief create a connected TCP pair over loopback.
     * @return socket pair.
     */
    inline FdPair tcpPair ()
    {
        using namespace details;

        int listener = checked (socket (AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0), "socket");
        sockaddr_in addr = loopback ();
        checked (bind (listener, reinterpret_cast<sockaddr*> (&addr), sizeof (addr)), "bind");
        checked (listen (listener, 1), "listen");
        addr = localAddress (listener);

        int client = checked (socket (AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0), "socket");
        checked (connect (client, reinterpret_cast<sockaddr*> (&addr), sizeof (addr)), "connect");
        int server = checked (accept4 (listener, nullptr, nullptr, SOCK_CLOEXEC | SOCK_NONBLOCK), "accept4");
        close (listener);
        setNonblock (client);

        int one = 1;
        checked (setsockopt (client, IPPROTO_TCP, TCP_NODELAY, &one, sizeof (one)), "setsockopt");
        checked (setsockopt (server, IPPROTO_TCP, TCP_NODELAY, &one, sizeof (one)), "setsockopt");
        return {client, server};
    }

    /**
     * @brief create a non-blocking loopback TCP listening socket.
     * @return listening socket.
     */
    inline int tcpListener ()
    {
        using namespace details;

        int listener = checked (socket (AF_INET, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0), "socket");
        int one = 1;
        checked (setsockopt (listener, SOL_SOCKET, SO_REUSEADDR, &one, sizeof (one)), "setsockopt");
        sockaddr_in addr = loopback ();
        checked (bind (listener, reinterpret_cast<sockaddr*> (&addr), sizeof (addr)), "bind");
        checked (listen (listener, SOMAXCONN), "listen");
        return listener;
    }

    /**
     * @brief create a connected UDP pair over loopback.
     * @return socket pair.
     */
    inline FdPair udpPair ()
    {
        using namespace details;

        int client = boundUdp ();
        int server = boundUdp ();
        sockaddr_in clientAddr = localAddress (client);
        sockaddr_in serverAddr = localAddress (server);
        checked (connect (client, reinterpret_cast<sockaddr*> (&serverAddr), sizeof (serverAddr)), "connect");
        checked (connect (server, reinterpret_cast<sockaddr*> (&clientAddr), sizeof (clientAddr)), "connect");
        return {client, server};
    }

    /**
     * @brief create a connected pair.
     * @param proto transport.
     * @return socket pair.
     */
    inline FdPair socketPair (Proto proto)
    {
        return proto == Proto::Tcp ? tcpPair () : udpPair ();
    }
}

#endif
