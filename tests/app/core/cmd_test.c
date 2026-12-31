/* SPDX-License-Identifier: MIT */
/* Commands and keys. */
#include "reading.h"
#include "test.h"

/* ---- suite: cmd and keys ---- */

static const char *say(const char *line)
{
    out_len = 0;
    out[0] = 0;
    while (*line)
        cmd_byte((uint8_t)*line++);
    cmd_byte('\n');
    while (cmd_busy())
        cmd_step();
    return out;
}

/* lines that are "ok" or "error ..." */
static uint32_t answers(const char *p)
{
    uint32_t n = 0;

    while (*p) {
        const char *end = strchr(p, '\n');
        if (!end)
            break;
        n += !strncmp(p, "ok\r", 3) || !strncmp(p, "error ", 6);
        p = end + 1;
    }
    return n;
}

static bool ends_ok(const char *s)
{
    size_t n = strlen(s);
    return n >= 4 && !strcmp(s + n - 4, "ok\r\n");
}

#define SAYS(line, part) CHECK(strstr(say(line), part) && answers(out) == 1, "%s -> %s", line, out)

static void type_in(const char *s)
{
    out_len = 0;
    out[0] = 0;
    for (; *s; s++)
        cmd_byte((uint8_t)*s);
}

/* while an answer waits for a job: looking, keys and "stop" still run; the rest waits its turn */
static void test_aside(void)
{
    type_in("lf\n");
    CHECK(cmd_busy() && cmd_listening() && !out_len, "pending: %s", out);
    static const char *const now[] = {"page\n", "texts\n", "key BACK\n", " write stop \n", "erase stop\n",
                                      "keys stop\n", "read stop\n", "simulate stop\n", "freq stop\n"};
    for (uint32_t i = 0; i < sizeof now / sizeof now[0]; i++) {
        type_in(now[i]);
        CHECK(answers(out) == 1 && cmd_busy() && cmd_listening(), "%s -> %s", now[i], out);
    }
    type_in("info\n");
    CHECK(!out_len && cmd_busy() && !cmd_listening(), "another waits: %s", out);
    for (int i = 0; i < 30000 && cmd_busy(); i++) {
        reading_step(++fake_now);
        cmd_step();
    }
    CHECK(!cmd_busy() && strstr(out, "version 0.1.0") && answers(out) == 2, "then both: %s", out);

    /* a screenshot goes out unbroken */
    type_in("shot\n");
    CHECK(!cmd_listening(), "nothing between its lines");
    while (cmd_busy())
        cmd_step();
}

void test_cmd(void)
{
    blank(true);
    put_app(&old_s);
    fake_now = 1000;
    input_init(0);
    app_init();
    cmd_init();

    static const char *const good[] = {"help", "info", "mem", "pages", "open about", "page", "texts",
                                       "key OK", "key power 100", "update", "update cancel"};
    for (uint32_t i = 0; i < sizeof good / sizeof good[0]; i++)
        CHECK(ends_ok(say(good[i])) && answers(out) == 1, "%s -> %s", good[i], out);
    SAYS("info", "version 0.1.0");
    SAYS("page", "about");
    SAYS("pages", "setup setup");
    SAYS("texts", "* Drive");
    SAYS("  info  ", "board OpenKey-F401-v1");
    SAYS("nonsense", "error unknown command");
    SAYS("open nowhere", "error unknown page");
    SAYS("open", "error unknown page");
    SAYS("key", "error which key");
    SAYS("key FOO", "error unknown key");
    SAYS("key OK 0", "error bad time");
    SAYS("key OK 99999999999999", "error bad time");
    SAYS("key OK -1", "error bad time");
    SAYS("key OK 1 2", "error too many words");
    SAYS("reboot now", "error too many words");
    SAYS("update please", "error");
    SAYS("update ok", "error no update");
    SAYS("setup", "error needs ok");
    SAYS("format yes", "error needs ok");
    SAYS("setup ok", "error already set up");
    SAYS("   ", "error empty");
    CHECK(!*say("") && !*say("\r"), "empty lines are not commands");
    out_len = 0;
    out[0] = 0;
    for (const char *c = "page\r\nwhoami\rpage\n"; *c; c++)
        cmd_byte((uint8_t)*c);
    CHECK(answers(out) == 3, "CR, LF and both: %s", out);

    static char longest[5000];
    memset(longest, 'a', sizeof longest - 1);
    SAYS(longest, "error line too long");
    memcpy(longest, "info", 4);
    SAYS(longest, "error line too long");
    SAYS("in\x01" "fo", "error not text");
    SAYS("\xff\xfe", "error not text");
    CHECK(ends_ok(say("page")), "works after that");

    /* a screenshot comes in strips and is complete */
    out_len = 0;
    for (const char *c = "shot\n"; *c; c++)
        cmd_byte((uint8_t)*c);
    int steps = 0;
    while (cmd_busy() && steps < 100) {
        uint32_t before = out_len;
        cmd_step();
        steps++;
        CHECK(out_len - before < 24000, "one strip at a time");
    }
    uint32_t chars = 0;
    for (const char *p = strchr(out, '\n') + 1; strncmp(p, "ok\r", 3); p = strchr(p, '\n') + 1)
        chars += (uint32_t)(strchr(p, '\r') - p);
    CHECK(steps == 14 && !strncmp(out, "240 320 rgb565\r\n", 16) && chars == 240 * 320 * 2 / 3 * 4 && ends_ok(out),
          "shot: %d steps, %u characters", steps, chars);
    CHECK(!strncmp(strchr(out, '\n') + 1, "AAABAAIA", 8), "little-endian pixels: %.12s", strchr(out, '\n') + 1);

    CHECK(!strcmp(say("set"), "brightness 100\r\ndim 30\r\noff 120\r\nsound all\r\nbattery lipo\r\npassword off\r\nkeymem on\r\nmlock none\r\nok\r\n"), "set: %s", out);
    SAYS("set brightness 10", "ok");
    SAYS("set brightness 55", "ok");
    SAYS("set dim 0", "ok");
    SAYS("set off 600", "ok");
    SAYS("set battery aa", "ok");
    CHECK(!strcmp(say("set"), "brightness 55\r\ndim 0\r\noff 600\r\nsound all\r\nbattery aa\r\npassword off\r\nkeymem on\r\nmlock none\r\nok\r\n"), "set: %s", out);
    static const char *const refused[] = {"set brightness 9", "set brightness 101", "set brightness", "set dim 45",
                                          "set dim -1", "set off 30", "set off 2m", "set off 99999999999",
                                          "set battery 1", "set battery nimh", "set volume 3", "set dim 15 30",
                                          "set brightness 0x20",
                                          "set password own", "set password 1", "set own 1234567", "set own 123456789",
                                          "set own 1234567g"};
    for (uint32_t i = 0; i < sizeof refused / sizeof refused[0]; i++)
        SAYS(refused[i], "error ");
    CHECK(strstr(say("set"), "brightness 55\r\ndim 0\r\noff 600\r\nsound all\r\nbattery aa"), "unchanged: %s", out);
    SAYS("set battery lipo", "ok");
    SAYS("info", "screen on");
    SAYS("help", "set [name value]");
    /* the longest lines arrive whole */
    SAYS("help", "one T5577 read, a K8678, or all words of an EM4305\r\n");
    SAYS("help", "block: one login and one block, write needs ok; gen1a: a backdoor read\r\n");
    SAYS("keys bogus", "|maker|stop|memory|forget ok]\r\n");

    fake_keys_seen = 0;
    say("key DOWN");
    say("key DOWN");
    CHECK(fake_keys_seen == 2, "two presses in a row: %d", fake_keys_seen);
    say("key POWER 1500");
    fake_keys_seen = 0;
    for (int i = 0; i < 200; i++) {
        input_step(fake_now += 10);
        for (ok_key_t k; input_next(&k);)
            CHECK(k == K_HELD_OFF, "only the off event");
        fake_keys_seen += 0;
    }

    static const char *const later[] = {"recovery", "reboot", "off"};
    int *const count[] = {&fake_recoveries, &fake_reboots, &fake_offs};
    for (int i = 0; i < 3; i++) {
        CHECK(ends_ok(say(later[i])) && !*count[i], "%s answers first", later[i]);
        app_step(fake_now - 50, true);
        CHECK(!*count[i], "%s waits, even with an earlier time", later[i]);
        app_step(fake_now += 1000, true);
        CHECK(*count[i] == 1, "%s happens", later[i]);
    }
    test_aside();
    CHECK(ends_ok(say("hang")) && fake_hangs == 1, "hang");

    CHECK(ends_ok(say("format ok")) && job_running() == JOB_FORMAT && !strcmp(ui_page(), "format"), "format ok");
    SAYS("format ok", "error busy");
    SAYS("info", "drive");
    run_job();
    CHECK(!job_error(), "formatted");

    /* noise: every line that is not empty gets exactly one answer */
    for (int round = 0; round < 3000; round++) {
        char line[200];
        uint32_t n = rnd() % sizeof line, plain = round & 1;
        for (uint32_t i = 0; i < n; i++) {
            uint8_t c = plain ? "info page key ok update shot_-0123456789 "[rnd() % 40] : (uint8_t)rnd();
            line[i] = (char)(c == '\n' || c == '\r' || !c ? '?' : c);
        }
        line[n] = 0;
        say(line);
        CHECK(answers(out) == (n ? 1u : 0u), "%u bytes: %u answers", n, answers(out));
    }
}

static uint32_t drain(ok_key_t *first)
{
    uint32_t n = 0;

    for (ok_key_t k; input_next(&k); n++) {
        if (!n && first)
            *first = k;
    }
    return n;
}

void test_keys(void)
{
    const uint32_t ok = 1u << K_OK, power = 1u << K_POWER;
    ok_key_t k = K_COUNT;
    uint32_t t = 0, n = 0;

    input_init(0);
    for (int i = 0; i < 40; i++) /* bouncing: never two equal samples */
        input_sample(t += 10, i & 1 ? ok : 0);
    CHECK(!drain(0), "bounce is not a press");
    input_sample(t += 10, ok);
    input_sample(t += 10, ok);
    CHECK(drain(&k) == 1 && k == K_OK, "one press");
    for (int i = 0; i < 100; i++)
        input_sample(t += 10, ok);
    CHECK(!drain(0), "held: no repeat");
    input_sample(t += 10, 0);
    input_sample(t += 10, ok);
    CHECK(!drain(0), "a short release is bounce too");
    input_sample(t += 10, 0);
    input_sample(t += 10, 0);
    input_sample(t += 10, 0x3FFF);
    input_sample(t += 10, 0x3FFF);
    CHECK(drain(0) == 14, "all keys at once");

    input_init(power); /* the press that switched it on */
    for (int i = 0; i < 300; i++)
        input_sample(t += 10, power);
    CHECK(!drain(0), "held from the start: nothing");
    input_sample(t += 10, 0);
    input_sample(t += 10, 0);
    for (int i = 0; i < 300; i++) {
        input_sample(t += 10, power);
        for (ok_key_t e; input_next(&e);) {
            n += e == K_HELD_OFF;
            if (e == K_HELD_OFF)
                CHECK(i >= 100 && i <= 103, "off after %d0 ms", i);
        }
    }
    CHECK(n == 1, "off once: %u", n);

    input_init(0);
    input_press(K_POWER, 1500, t);
    input_step(t - 50);
    CHECK(drain(&k) == 1 && k == K_POWER, "an earlier time does not switch off");

    input_init(0);
    input_press(K_POWER, 500, t);
    for (int i = 0; i < 200; i++)
        input_step(t += 10);
    CHECK(drain(&k) == 1 && k == K_POWER, "a short press of POWER does not switch off");
    CHECK(input_find("ok") == K_OK && input_find("OKK") < 0 && input_find("") < 0, "names");
}
