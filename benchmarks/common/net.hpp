#pragma once

#include "common/loop.hpp"

#include <utility>

#include <fcntl.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <sys/socket.h>
#include <unistd.h>

/// transport used by a benchmark.
enum class Proto
{
    Tcp,
    Udp,
};

/// a connected pair of loopback sockets, both non-blocking: first is the client, second the server.
using FdPair = std::pair<int, int>;

namespace net_detail
{
    inline int checked (int result, const char* what)
    {
        if (result == -1)
        {
            fatal (what);
        }
        return result;
    }

    inline sockaddr_in loopback (uint16_t port = 0)
    {
        sockaddr_in addr{};
        addr.sin_family = AF_INET;
        addr.sin_addr.s_addr = htonl (INADDR_LOOPBACK);
        addr.sin_port = htons (port);
        return addr;
    }

    inline sockaddr_in local_address (int fd)
    {
        sockaddr_in addr{};
        socklen_t len = sizeof (addr);
        checked (getsockname (fd, reinterpret_cast<sockaddr*> (&addr), &len), "getsockname");
        return addr;
    }

    inline void set_nonblock (int fd)
    {
        int flags = checked (fcntl (fd, F_GETFL), "fcntl");
        checked (fcntl (fd, F_SETFL, flags | O_NONBLOCK), "fcntl");
    }

    inline int bound_udp ()
    {
        int fd = checked (socket (AF_INET, SOCK_DGRAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0), "socket");
        sockaddr_in addr = loopback ();
        checked (bind (fd, reinterpret_cast<sockaddr*> (&addr), sizeof (addr)), "bind");
        return fd;
    }
}

/// create a connected TCP pair over loopback, with TCP_NODELAY on both ends.
inline FdPair tcp_pair ()
{
    using namespace net_detail;

    int listener = checked (socket (AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0), "socket");
    sockaddr_in addr = loopback ();
    checked (bind (listener, reinterpret_cast<sockaddr*> (&addr), sizeof (addr)), "bind");
    checked (listen (listener, 1), "listen");
    addr = local_address (listener);

    int client = checked (socket (AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0), "socket");
    checked (connect (client, reinterpret_cast<sockaddr*> (&addr), sizeof (addr)), "connect");
    int server = checked (accept4 (listener, nullptr, nullptr, SOCK_CLOEXEC | SOCK_NONBLOCK), "accept4");
    close (listener);
    set_nonblock (client);

    int one = 1;
    checked (setsockopt (client, IPPROTO_TCP, TCP_NODELAY, &one, sizeof (one)), "setsockopt");
    checked (setsockopt (server, IPPROTO_TCP, TCP_NODELAY, &one, sizeof (one)), "setsockopt");
    return {client, server};
}

/// create a pair of UDP sockets over loopback, each bound and connected to the other.
inline FdPair udp_pair ()
{
    using namespace net_detail;

    int client = bound_udp ();
    int server = bound_udp ();
    sockaddr_in client_addr = local_address (client);
    sockaddr_in server_addr = local_address (server);
    checked (connect (client, reinterpret_cast<sockaddr*> (&server_addr), sizeof (server_addr)), "connect");
    checked (connect (server, reinterpret_cast<sockaddr*> (&client_addr), sizeof (client_addr)), "connect");
    return {client, server};
}

/// create a connected pair of the given transport.
inline FdPair socket_pair (Proto proto)
{
    return proto == Proto::Tcp ? tcp_pair () : udp_pair ();
}
