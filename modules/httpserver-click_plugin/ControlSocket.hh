/*
 * Minimal client for Click's ControlSocket protocol (version 1.x).
 * Originally by Vinicius F. Garcia (2017); rewritten in 2026 to read the
 * greeting line and the "DATA <n>" framing properly.
 */
#ifndef CLICK_PLUGIN_CONTROLSOCKET_HH
#define CLICK_PLUGIN_CONTROLSOCKET_HH

#include <string>
#include <vector>

class ControlSocket {
public:
    ControlSocket(const std::string& host, int port);
    ~ControlSocket();

    bool connected() const { return _fd >= 0; }

    // READ handler.  Returns true and fills value on "200" replies.
    bool read(const std::string& handler, std::string& value);
    // WRITE handler [data].  Returns true on "200" replies.
    bool write(const std::string& handler, const std::string& data = "");

    // Element names, from the "list" handler.
    std::vector<std::string> elements();

    void close();

private:
    bool send_line(const std::string& line);
    bool read_line(std::string& line);
    bool read_bytes(size_t n, std::string& out);

    int _fd;
    std::string _buf;
};

#endif
