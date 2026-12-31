/* SPDX-License-Identifier: MIT */
/* The serial port's answers with a PC that reads, stops, or takes a packet now and then. The port behaves
 * like the USB driver: a transfer is sent packet by packet straight out of the FIFO. */
#include "serial_out.h"
#include "test.h"

#define FIFO      512u
#define PACKET    64u
#define RENDER_MS 25u  /* drawing one strip of a screenshot */
#define STRIPS    14u
#define LINES     48u  /* of a strip */
#define LINE      322u /* 320 characters and CR LF */

static char fifo[FIFO];
static uint32_t queued, armed, clock_ms, every; /* armed: of the transfer under way; every: ms a turn, 0 never */
static uint32_t packets; /* of a turn */
static bool plugged;

/* what the PC has: its size, its end, the longest run of a screenshot's line */
static char tail[32];
static uint32_t got_n, run, longest;

static void take(char c)
{
    memmove(tail, tail + 1, sizeof tail - 1);
    tail[sizeof tail - 1] = c;
    got_n++;
    run = c == 'A' ? run + 1 : c == '\n' ? 0 : run;
    longest = run > longest ? run : longest;
}

static uint32_t fifo_write(const char *s, uint32_t len)
{
    uint32_t n = len < FIFO - queued ? len : FIFO - queued;

    memcpy(fifo + queued, s, n);
    queued += n;
    return n;
}

static void fifo_flush(void)
{
    if (!armed)
        armed = queued;
}

static bool is_ready(void) { return plugged; }
static uint32_t now_ms(void) { return clock_ms; }

/* a millisecond goes by; the PC takes its packets when it is time */
static void task(void)
{
    clock_ms++;
    if (!every || clock_ms % every)
        return;
    for (uint32_t p = 0; p < packets && armed; p++) {
        uint32_t n = armed < PACKET ? armed : PACKET;
        for (uint32_t i = 0; i < n; i++)
            take(fifo[i]);
        memmove(fifo, fifo + n, queued - n);
        queued -= n;
        armed -= n;
        if (!armed) {
            serial_out_taken();
            fifo_flush();
        }
    }
}

static const serial_port_t port = {fifo_write, fifo_flush, is_ready, task, now_ms};

static void say(const char *s)
{
    serial_out_write(&port, s, (uint32_t)strlen(s));
}

/* one round of the main loop with a strip of a screenshot in it; returns its ms */
static uint32_t strip(void)
{
    static char line[LINE + 1];
    uint32_t start = clock_ms;

    memset(line, 'A', LINE - 2);
    memcpy(line + LINE - 2, "\r\n", 3);
    serial_out_round();
    for (uint32_t i = 0; i < RENDER_MS; i++)
        task();
    for (uint32_t i = 0; i < LINES; i++)
        say(line);
    return clock_ms - start;
}

/* every line the PC has is one of a screenshot, perhaps cut short */
static bool lines_whole(void)
{
    return longest <= LINE - 2;
}

static void fresh(uint32_t ms)
{
    queued = armed = got_n = run = longest = 0;
    plugged = false;
    say("x"); /* unplugged: forgets what was before */
    plugged = true;
    every = ms;
    packets = 1;
}

void test_serial(void)
{
    static const uint32_t rates[] = {0, 1, 2, 7, 30, 150, 199, 201, 450, 2000, 7000};
    uint32_t worst = 0;

    fresh(1);
    packets = 12; /* 768 kB/s */
    for (uint32_t i = 0; i < STRIPS; i++)
        strip();
    while (queued)
        task();
    CHECK(got_n == STRIPS * LINES * LINE && lines_whole(), "a reading PC gets all: %u", got_n);

    /* a shot the PC stops reading after some strips, then takes a packet now and then */
    for (uint32_t r = 0; r < sizeof rates / sizeof rates[0]; r++) {
        fresh(1);
        strip();
        strip();
        every = rates[r];
        for (uint32_t i = 0; i < 200; i++) {
            uint32_t ms = strip();
            worst = ms > worst ? ms : worst;
        }
        CHECK(lines_whole(), "lines, a packet every %u ms", rates[r]);
    }
    CHECK(worst <= RENDER_MS + SERIAL_WAIT_MS + 1, "worst round %u ms", worst);
    printf("  serial: worst round %u ms (%u of them drawing)\n", worst, RENDER_MS);

    /* never read: one wait, then nothing */
    fresh(0);
    CHECK(strip() == RENDER_MS + SERIAL_WAIT_MS, "the first wait");
    for (int i = 0; i < 100; i++)
        CHECK(strip() == RENDER_MS, "waits again");

    /* a command, and the PC reads again only now: its answer arrives, on a line of its own */
    serial_out_round();
    every = 1;
    got_n = 0;
    serial_out_retry();
    say("version 1\r\nok\r\n");
    while (queued)
        task();
    CHECK(!memcmp(tail + sizeof tail - 17, "\r\nversion 1\r\nok\r\n", 17) && lines_whole(),
          "answer after a stall: %u", got_n);

    /* a command from a PC that still does not read costs one wait */
    fresh(0);
    strip();
    serial_out_round();
    serial_out_retry();
    uint32_t start = clock_ms;
    for (int i = 0; i < 50; i++)
        say("a line of an answer\r\n");
    CHECK(clock_ms - start == SERIAL_WAIT_MS, "%u ms", clock_ms - start);

    fresh(1);
    plugged = false;
    CHECK(strip() == RENDER_MS && !queued, "unplugged");
}
