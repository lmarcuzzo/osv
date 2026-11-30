/*
 * osvnet - raw layer-2 access to OSv network interfaces for applications
 * (used by the Click OSv elements: FromOSvDevice, ToOSvDevice, ToOSvHost,
 * FromOSvHost).
 *
 * OSv runs applications and kernel in one address space, so an application
 * can hook into a network interface (struct ifnet) directly:
 *
 *   - device RX capture: frames received by the NIC are handed to the
 *     application instead of the OSv network stack (if_input is replaced);
 *   - device TX: frames are sent straight to the NIC driver (if_transmit);
 *   - host RX injection: frames are handed to the OSv stack as if they had
 *     been received by the NIC (original if_input);
 *   - host TX capture: frames the OSv stack sends to the NIC are handed to
 *     the application instead (if_transmit is replaced).
 *
 * This header has no dependency on OSv or BSD headers, so it can be included
 * from any C/C++ code.  The implementation lives in libosvnet.so.
 *
 * Threading: capture callbacks run on the producer thread (driver RX thread
 * or the thread that sent the packet).  Dequeue with osvnet_*_burst() from a
 * single consumer thread per queue.
 */
#ifndef OSVNET_H
#define OSVNET_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define OSVNET_API_VERSION 1

typedef struct osvnet_port osvnet_port;

/* A captured frame.  data/len are contiguous.  Release with osvnet_frame_free()
 * once the data is no longer needed (zero-copy: data usually points into the
 * driver's receive buffer). */
typedef struct osvnet_frame {
    unsigned char *data;
    uint32_t len;
    void *cookie;
} osvnet_frame;

typedef void (*osvnet_notify_fn)(void *arg);
typedef void (*osvnet_free_fn)(void *arg);

enum osvnet_queue {
    OSVNET_DEVICE_RX = 0,   /* frames received from the wire */
    OSVNET_HOST_TX = 1      /* frames the OSv stack wants to send */
};

typedef struct osvnet_stats {
    uint64_t queued[2];     /* indexed by enum osvnet_queue */
    uint64_t dropped[2];    /* queue full */
    uint64_t dev_tx;        /* frames sent to the device */
    uint64_t dev_tx_errors;
    uint64_t host_rx;       /* frames injected into the OSv stack */
} osvnet_stats;

/* Open an interface by name ("eth0", "eth1", ...).  Ports are reference
 * counted: opening the same name twice returns the same port.  Returns NULL
 * and fills err on failure. */
osvnet_port *osvnet_open(const char *ifname, char *err, size_t errlen);
void osvnet_close(osvnet_port *port);

const char *osvnet_name(const osvnet_port *port);
int osvnet_ifindex(const osvnet_port *port);
int osvnet_mac(const osvnet_port *port, unsigned char mac[6]);
int osvnet_mtu(const osvnet_port *port);
int osvnet_set_promisc(osvnet_port *port, int on);

/* Start capturing a queue.  At most one consumer per queue and port: returns
 * -EBUSY if the queue is already captured.  notify (may be NULL) is called
 * after a frame is queued.  qsize is rounded up to a power of two. */
int osvnet_capture_start(osvnet_port *port, enum osvnet_queue q,
                         unsigned qsize, osvnet_notify_fn notify, void *arg);
/* Stop capturing; queued frames are freed and the interface goes back to
 * normal OSv behaviour for that direction. */
void osvnet_capture_stop(osvnet_port *port, enum osvnet_queue q);

/* Dequeue up to n frames.  Returns the number dequeued. */
unsigned osvnet_burst(osvnet_port *port, enum osvnet_queue q,
                      osvnet_frame *frames, unsigned n);
/* Number of frames waiting in a queue. */
unsigned osvnet_pending(osvnet_port *port, enum osvnet_queue q);
void osvnet_frame_free(void *cookie);

/* Send a frame to the NIC (data is copied).  Returns 0 or -errno. */
int osvnet_device_tx(osvnet_port *port, const unsigned char *data, uint32_t len);
/* Send to the NIC, without copying, a frame received with osvnet_burst():
 * cookie is its frames[i].cookie, and data/len must lie within the bytes it
 * held.  The frame is handed to the driver (do not free the cookie) unless
 * -EOPNOTSUPP is returned: then the frame was copied by osvnet_burst() and
 * the caller keeps it (use osvnet_device_tx).  Returns 0 or -errno. */
int osvnet_device_tx_frame(osvnet_port *port, void *cookie,
                           const unsigned char *data, uint32_t len);
/* Hand a frame to the OSv network stack as if received on this NIC (data is
 * copied).  Returns 0 or -errno. */
int osvnet_host_rx(osvnet_port *port, const unsigned char *data, uint32_t len);

/* Receive polling window of the NIC, in microseconds (0 = off): after its
 * receive ring empties the driver keeps checking it for this long before it
 * sleeps on interrupts.  Returns 0, or -EOPNOTSUPP if the driver lacks it. */
int osvnet_set_rx_poll(osvnet_port *port, uint32_t usec);

void osvnet_get_stats(const osvnet_port *port, osvnet_stats *st);

/* Register a callback run when OSv asks the calling application to terminate
 * (osv::application::request_termination, e.g. the click_plugin "stop"). */
void osvnet_on_termination(void (*cb)(void));

#ifdef __cplusplus
}
#endif

#endif
