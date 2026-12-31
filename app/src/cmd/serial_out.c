/* SPDX-License-Identifier: MIT */
/* The port's FIFO is never emptied: the USB driver sends straight out of it, and a transfer that runs
 * short keeps its interrupt on for good. */
#include "serial_out.h"

static bool stuck;      /* nobody reads: drop at once until a packet is taken */
static bool torn;       /* something was dropped: end the half line first */
static uint32_t waited; /* ms of this round */

void serial_out_taken(void)
{
    stuck = false;
}

void serial_out_retry(void)
{
    stuck = false;
}

void serial_out_round(void)
{
    waited = 0;
}

/* false: not all of it went in within this round's budget */
static bool push(const serial_port_t *port, const char *s, uint32_t len, uint32_t start)
{
    while (len) {
        uint32_t n = port->write(s, len);
        s += n;
        len -= n;
        port->flush();
        if (!len)
            break;
        port->task();
        if (!port->ready() || waited + (port->millis() - start) >= SERIAL_WAIT_MS)
            return false;
    }
    return true;
}

void serial_out_write(const serial_port_t *port, const char *s, uint32_t len)
{
    if (!port->ready()) { /* unplugged: nothing in flight that could end "stuck" */
        stuck = torn = false;
        return;
    }
    if (stuck)
        return;
    uint32_t start = port->millis();
    torn = (torn && !push(port, "\r\n", 2, start)) || !push(port, s, len, start);
    stuck = torn && port->ready();
    waited += port->millis() - start;
}
