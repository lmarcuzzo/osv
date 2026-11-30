#include "ClickMetrics.hh"

#include <osv/clock.hh>
#include <osv/mount.h>
#include <osv/sched.hh>

#include <chrono>
#include <cstdlib>
#include <sys/statfs.h>
#include <sys/sysinfo.h>

static long now_ms()
{
    using namespace std::chrono;
    return duration_cast<milliseconds>(osv::clock::wall::now().time_since_epoch()).count();
}

static long thread_cpu_ms(int id)
{
    long ms = -1;
    sched::with_thread_by_id(id, [&](sched::thread* t) {
        if (t) {
            using namespace std::chrono;
            ms = duration_cast<milliseconds>(t->thread_clock()).count();
        }
    });
    return ms;
}

ClickMetrics::ClickMetrics(int click_thread_id, int control_port)
    : _thread_id(click_thread_id), _link_bps(DEFAULT_LINK_SPEED_BPS),
      _socket(new ControlSocket("127.0.0.1", control_port)),
      _prev_rx(0), _prev_tx(0)
{
    if (const char* v = getenv("CLICK_LINK_SPEED_BPS")) {
        double bps = strtod(v, nullptr);
        if (bps > 0) {
            _link_bps = bps;
        }
    }
    findPorts();
    long t = now_ms();
    _prev_cpu_ms = _prev_rx_ms = _prev_tx_ms = t;
    _prev_click_ms = thread_cpu_ms(_thread_id);
    _prev_rx = sumBytes(_rx);
    _prev_tx = sumBytes(_tx);
}

void ClickMetrics::finish()
{
    _socket->close();
}

void ClickMetrics::findPorts()
{
    _rx.clear();
    _tx.clear();
    for (auto& name : _socket->elements()) {
        std::string cls;
        if (!_socket->read(name + ".class", cls)) {
            continue;
        }
        if (cls == "FromOSvDevice") {
            _rx.push_back(name);
        } else if (cls == "ToOSvDevice") {
            _tx.push_back(name);
        }
    }
}

unsigned long long ClickMetrics::sumBytes(const std::vector<std::string>& elements)
{
    unsigned long long total = 0;
    for (auto& name : elements) {
        std::string v;
        if (_socket->read(name + ".bytes", v)) {
            total += std::strtoull(v.c_str(), nullptr, 10);
        }
    }
    return total;
}

long ClickMetrics::rate(unsigned long long bytes, unsigned long long& prev_bytes, long& prev_ms)
{
    long t = now_ms();
    long dt = t - prev_ms;
    unsigned long long db = bytes >= prev_bytes ? bytes - prev_bytes : 0;
    prev_ms = t;
    prev_bytes = bytes;
    if (dt <= 0) {
        return 0;
    }
    double bps = db * 8.0 * 1000.0 / dt;
    long pct = (long) (bps * 100.0 / _link_bps);
    return pct > 100 ? 100 : pct;
}

long ClickMetrics::getNetRX()
{
    return rate(sumBytes(_rx), _prev_rx, _prev_rx_ms);
}

long ClickMetrics::getNetTX()
{
    return rate(sumBytes(_tx), _prev_tx, _prev_tx_ms);
}

int ClickMetrics::getCPU()
{
    long t = now_ms();
    long click = thread_cpu_ms(_thread_id);
    long dt = t - _prev_cpu_ms;
    long dc = (click >= 0 && _prev_click_ms >= 0) ? click - _prev_click_ms : 0;
    _prev_cpu_ms = t;
    _prev_click_ms = click;
    if (dt <= 0 || dc < 0) {
        return 0;
    }
    int pct = (int) (dc * 100 / dt);
    return pct > 100 ? 100 : pct;
}

int ClickMetrics::getDisk()
{
    struct statfs st;
    for (osv::mount_desc mount : osv::current_mounts()) {
        if (mount.type == "zfs" && statfs(mount.path.c_str(), &st) == 0 && st.f_blocks) {
            return 100 - (int) ((double) st.f_bfree / (double) st.f_blocks * 100);
        }
    }
    return 0;
}

int ClickMetrics::getMemory()
{
    struct sysinfo info;
    sysinfo(&info);
    if (!info.totalram) {
        return 0;
    }
    return 100 - (int) ((double) info.freeram / (double) info.totalram * 100);
}
