/*
 * osvnet - raw layer-2 access to OSv network interfaces.  See include/osvnet.h.
 *
 * Copyright (C) 2026 Leonardo Marcuzzo
 * BSD license, as the rest of OSv.
 */

#include "include/osvnet.h"

#include <osv/app.hh>
#include <osv/debug.h>
#include <osv/mutex.h>
#include <osv/sched.hh>
#include <lockfree/ring.hh>

#include <bsd/porting/netport.h>
#include <bsd/sys/sys/param.h>
#include <bsd/sys/sys/mbuf.h>
#include <bsd/sys/net/if.h>
#include <bsd/sys/net/if_var.h>
#include <bsd/sys/net/if_dl.h>
#include <bsd/sys/net/ethernet.h>

#include <atomic>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <string>
#include <vector>

namespace {

// Bounded FIFO of mbufs.  Producers may be several threads (e.g. sockets
// sending through the stack), so it is protected by a mutex.
class mbuf_ring {
public:
    void init(unsigned qsize) {
        unsigned n = 1;
        while (n < qsize) {
            n <<= 1;
        }
        SCOPE_LOCK(_lock);
        _slots.assign(n, nullptr);
        _mask = n - 1;
        _head = _tail = 0;
        _count.store(0, std::memory_order_seq_cst);
    }
    // Pushes only while *active, tested under the ring lock: a capture stop
    // (deactivate) cannot slip between the test and the push.
    bool push(mbuf* m, const std::atomic<bool>& active) {
        SCOPE_LOCK(_lock);
        if (!active.load(std::memory_order_relaxed) || _tail - _head > _mask) {
            return false;
        }
        _slots[_tail++ & _mask] = m;
        _count.store(_tail - _head, std::memory_order_seq_cst);
        return true;
    }
    mbuf* pop() {
        SCOPE_LOCK(_lock);
        if (_head == _tail) {
            return nullptr;
        }
        mbuf* m = _slots[_head++ & _mask];
        _count.store(_tail - _head, std::memory_order_seq_cst);
        return m;
    }
    // Clears *active under the ring lock (see push).
    void deactivate(std::atomic<bool>& active) {
        SCOPE_LOCK(_lock);
        active.store(false, std::memory_order_release);
    }
    // Lock-free reads: usable in a wait_until() predicate, which must not sleep.
    unsigned size() const { return _count.load(std::memory_order_seq_cst); }
    unsigned capacity() const { return _mask + 1; }
private:
    mutex _lock;
    std::vector<mbuf*> _slots;
    unsigned _mask = 0;
    unsigned _head = 0, _tail = 0;
    std::atomic<unsigned> _count{0};
};

// Queue of frames from producers (driver receive thread, or socket threads
// sending through the stack) to Click.  The device receive queue has a single
// producer and a single consumer, so it uses OSv's lock-free ring_spsc (the
// one behind its net channels); the host queue keeps the locked ring.
//
// Producers run inside produce_begin()/produce_end(), which also cover the
// notify call after the push; deactivate() clears the active flag and waits
// until no producer is inside, so after it no frame is queued and no notify
// callback (into a Click element about to be destroyed) is running.
class frame_queue {
public:
    static constexpr unsigned spsc_max = 4096;
    void init(unsigned qsize, bool single_producer) {
        unsigned n = 1;
        while (n < qsize && n < spsc_max) {
            n <<= 1;
        }
        _single = single_producer;
        _cap = n;
        if (!_single) {
            _locked.init(n);
        }
        // The spsc ring is empty here: deactivate() + drain ran at the last stop.
    }
    void produce_begin() { _producers.fetch_add(1, std::memory_order_seq_cst); }
    void produce_end() { _producers.fetch_sub(1, std::memory_order_release); }
    bool push(mbuf* m, const std::atomic<bool>& active) {
        if (!_single) {
            return _locked.push(m, active);
        }
        return active.load(std::memory_order_seq_cst) && _spsc.size() < _cap && _spsc.push(m);
    }
    mbuf* pop() {
        if (!_single) {
            return _locked.pop();
        }
        mbuf* m;
        return _spsc.pop(m) ? m : nullptr;
    }
    // The fence pairs a producer's waiter store with the consumer's pop (see
    // hook_input and osvnet_burst): ring_spsc::size() loads are relaxed.
    unsigned size() const {
        if (!_single) {
            return _locked.size();
        }
        std::atomic_thread_fence(std::memory_order_seq_cst);
        return _spsc.size();
    }
    unsigned capacity() const { return _cap; }
    void deactivate(std::atomic<bool>& active) {
        if (_single) {
            active.store(false, std::memory_order_seq_cst);
        } else {
            _locked.deactivate(active);
        }
        while (_producers.load(std::memory_order_seq_cst)) {
            sched::thread::yield();
        }
    }
private:
    bool _single = false;
    unsigned _cap = 1024;
    std::atomic<int> _producers{0};
    mbuf_ring _locked;
    ring_spsc<mbuf*, unsigned, spsc_max> _spsc;
};

struct queue_state {
    std::atomic<bool> active{false};
    frame_queue ring;
    osvnet_notify_fn notify = nullptr;
    void* arg = nullptr;
    std::atomic<uint64_t> queued{0}, dropped{0};
    // Driver receive thread sleeping until the ring has room (see hook_input).
    std::atomic<sched::thread*> waiter{nullptr};
    std::atomic<uint64_t> waits{0};
};

} // namespace

struct osvnet_port {
    std::string name;
    struct ifnet* ifp = nullptr;
    int refs = 0;
    // Original driver/stack entry points, saved when the port is opened.
    void (*orig_input)(struct ifnet*, struct mbuf*) = nullptr;
    int (*orig_transmit)(struct ifnet*, struct mbuf*) = nullptr;
    queue_state q[2];
    std::atomic<uint64_t> dev_tx{0}, dev_tx_errors{0}, host_rx{0};
};

namespace {

mutex ports_lock;
std::map<std::string, osvnet_port*> ports_by_name;
// Lookup from the hooks (hot path): indexed by if_index.
constexpr int max_ifindex = 256;
std::atomic<osvnet_port*> ports_by_index[max_ifindex];

osvnet_port* port_of(struct ifnet* ifp)
{
    if (ifp->if_index >= max_ifindex) {
        return nullptr;
    }
    return ports_by_index[ifp->if_index].load(std::memory_order_acquire);
}

bool enqueue(osvnet_port* p, queue_state& qs, mbuf* m)
{
    qs.ring.produce_begin();
    if (!qs.ring.push(m, qs.active)) {
        qs.ring.produce_end();
        qs.dropped.fetch_add(1, std::memory_order_relaxed);
        m_freem(m);
        return false;
    }
    qs.queued.fetch_add(1, std::memory_order_relaxed);
    // Still inside produce_begin/end: a capture stop waits for this call.
    if (osvnet_notify_fn fn = qs.notify) {
        fn(qs.arg);
    }
    qs.ring.produce_end();
    return true;
}

// Replaces ifp->if_input: frames from the driver.
void hook_input(struct ifnet* ifp, struct mbuf* m)
{
    osvnet_port* p = port_of(ifp);
    if (!p) {
        m_freem(m);
        return;
    }
    queue_state& qs = p->q[OSVNET_DEVICE_RX];
    // Back-pressure: hook_input runs on the driver's receive thread.  When
    // Click's ring is full, that thread sleeps here instead of dropping the
    // frame, so it stops taking frames from the NIC; the NIC (the host, for
    // virtio) drops the excess without costing guest CPU.  Click wakes it
    // when the ring is half empty (osvnet_burst).
    while (qs.active.load(std::memory_order_acquire)) {
        if (qs.ring.size() < qs.ring.capacity() || !sched::preemptable()) {
            enqueue(p, qs, m);
            return;
        }
        auto half = qs.ring.capacity() / 2;
        qs.waits.fetch_add(1, std::memory_order_relaxed);
        qs.waiter.store(sched::thread::current(), std::memory_order_seq_cst);
        sched::thread::wait_until([&] {
            return qs.ring.size() <= half || !qs.active.load(std::memory_order_acquire);
        });
        qs.waiter.store(nullptr, std::memory_order_seq_cst);
    }
    p->orig_input(ifp, m);
}

// Wakes the receive thread sleeping in hook_input, if any.
void wake_waiter(queue_state& qs)
{
    if (sched::thread* t = qs.waiter.load(std::memory_order_seq_cst)) {
        t->wake();
    }
}

// Replaces ifp->if_transmit: frames from the OSv stack.
int hook_transmit(struct ifnet* ifp, struct mbuf* m)
{
    osvnet_port* p = port_of(ifp);
    if (!p) {
        m_freem(m);
        return ENXIO;
    }
    queue_state& qs = p->q[OSVNET_HOST_TX];
    if (qs.active.load(std::memory_order_acquire)) {
        enqueue(p, qs, m);
        return 0;
    }
    return p->orig_transmit(ifp, m);
}

void drain(frame_queue& ring)
{
    while (mbuf* m = ring.pop()) {
        m_freem(m);
    }
}

// Cookies: an mbuf pointer, or (malloc'd buffer | 1) when a chained mbuf had
// to be copied into contiguous memory.
void* malloc_cookie(void* buf) { return reinterpret_cast<void*>(reinterpret_cast<uintptr_t>(buf) | 1); }

} // namespace

extern "C" {

osvnet_port* osvnet_open(const char* ifname, char* err, size_t errlen)
{
    SCOPE_LOCK(ports_lock);
    auto it = ports_by_name.find(ifname);
    if (it != ports_by_name.end()) {
        it->second->refs++;
        return it->second;
    }
    struct ifnet* ifp = ifunit_ref(ifname);
    if (!ifp) {
        if (err) {
            snprintf(err, errlen, "no such network interface '%s'", ifname);
        }
        return nullptr;
    }
    if (ifp->if_index >= max_ifindex) {
        if_rele(ifp);
        if (err) {
            snprintf(err, errlen, "interface index %d too large", ifp->if_index);
        }
        return nullptr;
    }
    auto p = new osvnet_port;
    p->name = ifname;
    p->ifp = ifp;
    p->refs = 1;
    p->orig_input = ifp->if_input;
    p->orig_transmit = ifp->if_transmit;
    ports_by_index[ifp->if_index].store(p, std::memory_order_release);
    ports_by_name[ifname] = p;
    // Install the hooks.  They pass traffic through untouched until a queue
    // is captured.
    ifp->if_input = hook_input;
    ifp->if_transmit = hook_transmit;
    return p;
}

void osvnet_close(osvnet_port* p)
{
    if (!p) {
        return;
    }
    SCOPE_LOCK(ports_lock);
    if (--p->refs > 0) {
        return;
    }
    for (int q = 0; q < 2; q++) {
        p->q[q].ring.deactivate(p->q[q].active);
        wake_waiter(p->q[q]);
    }
    struct ifnet* ifp = p->ifp;
    if (ifp->if_input == hook_input) {
        ifp->if_input = p->orig_input;
    }
    if (ifp->if_transmit == hook_transmit) {
        ifp->if_transmit = p->orig_transmit;
    }
    ports_by_name.erase(p->name);
    // The hooks may still be running on another thread for a moment; keep
    // the port object alive (it is small) but empty its queues.
    for (int q = 0; q < 2; q++) {
        drain(p->q[q].ring);
    }
    if_rele(ifp);
}

const char* osvnet_name(const osvnet_port* p)
{
    return p->name.c_str();
}

int osvnet_ifindex(const osvnet_port* p)
{
    return p->ifp->if_index;
}

int osvnet_mac(const osvnet_port* p, unsigned char mac[6])
{
    if (!p->ifp->if_addr) {
        return -ENOENT;
    }
    memcpy(mac, IF_LLADDR(p->ifp), 6);
    return 0;
}

int osvnet_mtu(const osvnet_port* p)
{
    return p->ifp->if_mtu;
}

int osvnet_set_promisc(osvnet_port* p, int on)
{
    return -ifpromisc(p->ifp, on ? 1 : 0);
}

int osvnet_capture_start(osvnet_port* p, enum osvnet_queue q, unsigned qsize,
                         osvnet_notify_fn notify, void* arg)
{
    SCOPE_LOCK(ports_lock);
    queue_state& qs = p->q[q];
    if (qs.active.load()) {
        return -EBUSY;
    }
    qs.ring.init(qsize ? qsize : 1024, q == OSVNET_DEVICE_RX);
    qs.notify = notify;
    qs.arg = arg;
    qs.active.store(true, std::memory_order_release);
    return 0;
}

void osvnet_capture_stop(osvnet_port* p, enum osvnet_queue q)
{
    SCOPE_LOCK(ports_lock);
    queue_state& qs = p->q[q];
    qs.ring.deactivate(qs.active);   // no producer inside after this
    wake_waiter(qs);
    qs.notify = nullptr;
    drain(qs.ring);
}

unsigned osvnet_burst(osvnet_port* p, enum osvnet_queue q,
                      osvnet_frame* frames, unsigned n)
{
    queue_state& qs = p->q[q];
    unsigned i = 0;
    while (i < n) {
        mbuf* m = qs.ring.pop();
        if (!m) {
            break;
        }
        uint32_t len = m->M_dat.MH.MH_pkthdr.len;
        if (m->m_hdr.mh_next == nullptr) {
            // Zero-copy: hand out the driver's buffer.
            frames[i].data = mtod(m, unsigned char*);
            frames[i].len = m->m_hdr.mh_len;
            frames[i].cookie = m;
        } else {
            void* buf = malloc(len);
            if (!buf) {
                m_freem(m);
                qs.dropped.fetch_add(1, std::memory_order_relaxed);
                continue;
            }
            m_copydata(m, 0, len, static_cast<caddr_t>(buf));
            m_freem(m);
            frames[i].data = static_cast<unsigned char*>(buf);
            frames[i].len = len;
            frames[i].cookie = malloc_cookie(buf);
        }
        i++;
    }
    if (q == OSVNET_DEVICE_RX && qs.ring.size() <= qs.ring.capacity() / 2) {
        wake_waiter(qs);
    }
    return i;
}

unsigned osvnet_pending(osvnet_port* p, enum osvnet_queue q)
{
    return p->q[q].ring.size();
}

void osvnet_frame_free(void* cookie)
{
    auto v = reinterpret_cast<uintptr_t>(cookie);
    if (v & 1) {
        free(reinterpret_cast<void*>(v & ~uintptr_t(1)));
    } else if (cookie) {
        m_freem(static_cast<mbuf*>(cookie));
    }
}

static mbuf* make_mbuf(osvnet_port* p, const unsigned char* data, uint32_t len)
{
    return m_devget(const_cast<char*>(reinterpret_cast<const char*>(data)),
                    len, 0, p->ifp, nullptr);
}

static int device_tx_mbuf(osvnet_port* p, mbuf* m)
{
    int r = p->orig_transmit(p->ifp, m);
    if (r) {
        p->dev_tx_errors.fetch_add(1, std::memory_order_relaxed);
        return -r;
    }
    p->dev_tx.fetch_add(1, std::memory_order_relaxed);
    return 0;
}

int osvnet_device_tx_frame(osvnet_port* p, void* cookie,
                           const unsigned char* data, uint32_t len)
{
    auto v = reinterpret_cast<uintptr_t>(cookie);
    if (!cookie || (v & 1)) {
        return -EOPNOTSUPP;         // copied frame (malloc cookie): not an mbuf
    }
    // The frame's own mbuf (one mbuf, from osvnet_burst): point it at the
    // bytes to send, which lie within the frame it held, and hand it over.
    mbuf* m = static_cast<mbuf*>(cookie);
    m->m_hdr.mh_data = reinterpret_cast<caddr_t>(const_cast<unsigned char*>(data));
    m->m_hdr.mh_len = len;
    m->M_dat.MH.MH_pkthdr.len = len;
    m->M_dat.MH.MH_pkthdr.csum_flags = 0;   // receive-side flags mean nothing on transmit
    return device_tx_mbuf(p, m);
}

int osvnet_device_tx(osvnet_port* p, const unsigned char* data, uint32_t len)
{
    mbuf* m = make_mbuf(p, data, len);
    if (!m) {
        p->dev_tx_errors.fetch_add(1, std::memory_order_relaxed);
        return -ENOBUFS;
    }
    return device_tx_mbuf(p, m);
}

int osvnet_host_rx(osvnet_port* p, const unsigned char* data, uint32_t len)
{
    mbuf* m = make_mbuf(p, data, len);
    if (!m) {
        return -ENOBUFS;
    }
    p->host_rx.fetch_add(1, std::memory_order_relaxed);
    p->orig_input(p->ifp, m);
    return 0;
}

int osvnet_set_rx_poll(osvnet_port* p, uint32_t usec)
{
    if (!p->ifp->if_set_rx_poll) {
        return -EOPNOTSUPP;
    }
    return -p->ifp->if_set_rx_poll(p->ifp, uint64_t(usec) * 1000);
}

void osvnet_get_stats(const osvnet_port* p, osvnet_stats* st)
{
    for (int q = 0; q < 2; q++) {
        st->queued[q] = p->q[q].queued.load();
        st->dropped[q] = p->q[q].dropped.load();
    }
    st->dev_tx = p->dev_tx.load();
    st->dev_tx_errors = p->dev_tx_errors.load();
    st->host_rx = p->host_rx.load();
}

void osvnet_on_termination(void (*cb)(void))
{
    osv::this_application::on_termination_request([cb] { cb(); });
}

} // extern "C"
