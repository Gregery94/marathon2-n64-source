/*
 * Stand-in for standalone Asio. Networking is compiled out of the N64 build,
 * but a few headers that the game includes still name Asio types in class
 * members. These empty types let those headers compile; nothing calls them.
 */
#ifndef ALEPHONE_N64_ASIO_STUB_HPP
#define ALEPHONE_N64_ASIO_STUB_HPP
#include <array>
#include <string>
namespace asio {
struct io_context { io_context() = default; };
namespace ip {
struct address_v4 { std::array<unsigned char, 4> to_bytes() const { return {}; } };
struct address {
    bool is_v4() const { return true; }
    std::string to_string() const { return "0.0.0.0"; }
    address_v4 to_v4() const { return {}; }
};
template <typename Tag> struct basic_endpoint {
    basic_endpoint() = default;
    address addr() const { return {}; }
    unsigned short port() const { return 0; }
};
template <typename Tag> struct basic_socket {
    template <typename... A> basic_socket(A &&...) {}
    basic_endpoint<Tag> remote_endpoint() const { return {}; }
    basic_endpoint<Tag> local_endpoint() const { return {}; }
};
struct tcp_tag {}; struct udp_tag {};
struct tcp {
    using endpoint = basic_endpoint<tcp_tag>;
    using socket = basic_socket<tcp_tag>;
    struct acceptor { template <typename... A> acceptor(A &&...) {} };
    struct resolver { template <typename... A> resolver(A &&...) {} };
};
struct udp {
    using endpoint = basic_endpoint<udp_tag>;
    using socket = basic_socket<udp_tag>;
};
}
}
#endif
