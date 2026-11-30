#include "ControlSocket.hh"

#include <cstdlib>
#include <cstring>
#include <netdb.h>
#include <netinet/in.h>
#include <sstream>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

ControlSocket::ControlSocket(const std::string& host, int port)
    : _fd(-1)
{
    struct addrinfo hints = {}, *res = nullptr;
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_STREAM;
    if (getaddrinfo(host.c_str(), std::to_string(port).c_str(), &hints, &res) != 0) {
        return;
    }
    int fd = socket(res->ai_family, res->ai_socktype, res->ai_protocol);
    if (fd >= 0) {
        struct timeval tv = {2, 0};
        setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
        if (connect(fd, res->ai_addr, res->ai_addrlen) == 0) {
            _fd = fd;
        } else {
            ::close(fd);
        }
    }
    freeaddrinfo(res);
    std::string greeting;
    // "Click::ControlSocket/1.3"
    if (_fd >= 0 && (!read_line(greeting) || greeting.compare(0, 20, "Click::ControlSocket") != 0)) {
        close();
    }
}

ControlSocket::~ControlSocket()
{
    close();
}

void ControlSocket::close()
{
    if (_fd >= 0) {
        send_line("QUIT");
        ::close(_fd);
        _fd = -1;
    }
}

bool ControlSocket::send_line(const std::string& line)
{
    if (_fd < 0) {
        return false;
    }
    std::string l = line + "\n";
    size_t off = 0;
    while (off < l.size()) {
        ssize_t r = ::write(_fd, l.data() + off, l.size() - off);
        if (r <= 0) {
            close();
            return false;
        }
        off += r;
    }
    return true;
}

bool ControlSocket::read_line(std::string& line)
{
    while (true) {
        auto pos = _buf.find('\n');
        if (pos != std::string::npos) {
            line = _buf.substr(0, pos);
            if (!line.empty() && line.back() == '\r') {
                line.pop_back();
            }
            _buf.erase(0, pos + 1);
            return true;
        }
        char tmp[512];
        ssize_t r = ::read(_fd, tmp, sizeof(tmp));
        if (r <= 0) {
            return false;
        }
        _buf.append(tmp, r);
    }
}

bool ControlSocket::read_bytes(size_t n, std::string& out)
{
    while (_buf.size() < n) {
        char tmp[512];
        ssize_t r = ::read(_fd, tmp, sizeof(tmp));
        if (r <= 0) {
            return false;
        }
        _buf.append(tmp, r);
    }
    out = _buf.substr(0, n);
    _buf.erase(0, n);
    return true;
}

bool ControlSocket::read(const std::string& handler, std::string& value)
{
    std::string status, data;
    if (!send_line("READ " + handler) || !read_line(status)) {
        return false;
    }
    // Success: "200 Read handler 'x' OK" then "DATA <n>" and n bytes.
    if (status.compare(0, 3, "200") != 0) {
        return false;
    }
    if (!read_line(data) || data.compare(0, 5, "DATA ") != 0) {
        return false;
    }
    size_t n = std::strtoul(data.c_str() + 5, nullptr, 10);
    return read_bytes(n, value);
}

bool ControlSocket::write(const std::string& handler, const std::string& data)
{
    std::string status;
    std::string cmd = data.empty() ? "WRITE " + handler
                                   : "WRITEDATA " + handler + " " + std::to_string(data.size());
    if (!send_line(cmd)) {
        return false;
    }
    if (!data.empty()) {
        if (::write(_fd, data.data(), data.size()) != (ssize_t) data.size()) {
            close();
            return false;
        }
    }
    return read_line(status) && status.compare(0, 3, "200") == 0;
}

std::vector<std::string> ControlSocket::elements()
{
    std::vector<std::string> names;
    std::string v;
    if (!read("list", v)) {
        return names;
    }
    // First line: number of elements; then one name per line.
    std::istringstream in(v);
    std::string line;
    std::getline(in, line);
    while (std::getline(in, line)) {
        if (!line.empty()) {
            names.push_back(line);
        }
    }
    return names;
}
