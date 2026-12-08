#pragma once

#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
using Socket = SOCKET;
inline constexpr Socket invalid_socket = INVALID_SOCKET;
#else
#include <arpa/inet.h>
#include <sys/socket.h>
using Socket = int;
inline constexpr Socket invalid_socket = -1;
#endif

#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <string_view>

class Connection {
public:
    explicit Connection(Socket socket);
    ~Connection();
    Connection(const Connection&) = delete;
    Connection& operator=(const Connection&) = delete;
    int receive(char* data, int size) const;
    bool send(std::string_view data) const;
    void finish() const;

private:
    Socket socket_;
};

struct Request {
    std::string method;
    std::string target;
    std::map<std::string, std::string, std::less<>> headers;
    std::optional<std::uint64_t> length;
    std::string initial_body;
    std::string_view header(std::string_view name) const;
};

std::optional<Request> read_request(const Connection& connection, std::uint16_t port);
bool send_headers(const Connection& connection, std::string_view status, std::string_view type,
                  std::uint64_t length, std::string_view extra = {});
void respond(const Connection& connection, std::string_view status, std::string_view body,
             std::string_view type = "text/plain; charset=utf-8", std::string_view extra = {});
std::optional<std::uint64_t> parse_number(std::string_view value);

