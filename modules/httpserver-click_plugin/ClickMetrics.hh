/*
 * Metrics of the running Click router, for /click_plugin/metrics.
 *
 * CPU    - CPU time used by the Click thread since the previous sample, in %
 * Disk   - used space of the ZFS root filesystem, in %
 * Memory - used memory of the whole VM, in % (OSv has one address space)
 * Net RX - bytes received by all FromOSvDevice elements since the previous
 *          sample, as % of the link speed
 * Net TX - bytes sent by all ToOSvDevice elements, likewise
 *
 * The link speed is 1 Gbit/s unless the environment variable
 * CLICK_LINK_SPEED_BPS says otherwise (OSv boot option
 * --env=CLICK_LINK_SPEED_BPS=10000000000 for 10 Gbit/s).
 *
 * Router ports are found by element class through the ControlSocket, so any
 * function that uses FromOSvDevice/ToOSvDevice is measured.
 */
#ifndef CLICK_PLUGIN_METRICS_HH
#define CLICK_PLUGIN_METRICS_HH

#include "ControlSocket.hh"

#include <memory>
#include <string>
#include <vector>

class ClickMetrics {
public:
    static constexpr double DEFAULT_LINK_SPEED_BPS = 1e9;

    ClickMetrics(int click_thread_id, int control_port);

    int getCPU();
    int getDisk();
    int getMemory();
    long getNetTX();
    long getNetRX();
    void finish();

private:
    void findPorts();
    unsigned long long sumBytes(const std::vector<std::string>& elements);
    long rate(unsigned long long bytes, unsigned long long& prev_bytes, long& prev_ms);

    int _thread_id;
    double _link_bps;
    std::unique_ptr<ControlSocket> _socket;
    std::vector<std::string> _rx, _tx;
    long _prev_cpu_ms, _prev_click_ms;
    long _prev_rx_ms, _prev_tx_ms;
    unsigned long long _prev_rx, _prev_tx;
};

#endif
