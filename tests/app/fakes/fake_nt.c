/* SPDX-License-Identifier: MIT */
#include "fake_nt.h"

#include <string.h>

#include "fake_rf.h"

fake_nt_t fake_nt;

void fake_nt_reset(void)
{
    memset(&fake_nt, 0, sizeof fake_nt);
    fake_nt.lie_page = fake_nt.refuse_page = fake_nt.tear_page = -1;
}

uint8_t *fake_nt_page(uint32_t page)
{
    return fake_nt.mem + 4 * page;
}

static const struct {
    uint8_t type, pages, version[8];
} models[] = {
    {NT_UL, 16, {0}},
    {NT_UL11, 20, {0, 4, 3, 1, 1, 0, 0x0B, 3}},
    {NT_UL21, 41, {0, 4, 3, 1, 1, 0, 0x0E, 3}},
    {NT_NANO, 11, {0, 4, 3, 1, 2, 0, 0x0B, 3}},
    {NT_ULC, 48, {0}},
    {NT_203, 42, {0}},
    {NT_210, 20, {0, 4, 4, 1, 1, 0, 0x0B, 3}},
    {NT_212, 41, {0, 4, 4, 1, 1, 0, 0x0E, 3}},
    {NT_213, 45, {0, 4, 4, 2, 1, 0, 0x0F, 3}},
    {NT_215, 135, {0, 4, 4, 2, 1, 0, 0x11, 3}},
    {NT_216, 231, {0, 4, 4, 2, 1, 0, 0x13, 3}},
    {NT_I2C1K, 236, {0, 4, 4, 5, 2, 1, 0x13, 3}},
    {NT_I2CP1K, 236, {0, 4, 4, 5, 2, 2, 0x13, 3}},
    {NT_MIKRON, 41, {0, 0x34, 0x21, 1, 1, 0, 0x0E, 3}},
    {NT_FEIJU213, 45, {0, 0x53, 4, 2, 1, 0, 0x0F, 3}},
    {NT_FM11, 56, {0}},
    {NT_UNKNOWN, 60, {0, 4, 9, 9, 9, 9, 0x0F, 3}},
};

void fake_ntag(nt_type_t type, uint32_t side)
{
    static const uint8_t uid[7] = {0x04, 0x11, 0x22, 0x33, 0x44, 0x55, 0x66};
    const nt_info_t *t = &nt_types[type];
    fake_nt_t *m = &fake_nt;

    fake_nt_reset();
    m->on = true;
    m->type = (uint8_t)type;
    for (uint32_t i = 0; i < sizeof models / sizeof models[0]; i++) {
        if (models[i].type == type) {
            m->pages = models[i].pages;
            memcpy(m->version, models[i].version, 8);
        }
    }
    m->has_version = m->version[1] != 0;
    m->has_signature = t->flags & NT_SIG;
    m->ulc_answers = type == NT_ULC;
    for (uint32_t i = 0; i < 32; i++)
        m->signature[i] = (uint8_t)(i + 1);
    for (uint32_t i = 16; i < 4u * m->pages; i++)
        m->mem[i] = (uint8_t)(i * 5 + 3);
    static const uint8_t head[16] = {0x04, 0x11, 0x22, 0xBF, 0x33, 0x44, 0x55, 0x66, 0x44, 0x48, 0, 0, 0xE1, 0x10, 0x12, 0};
    memcpy(m->mem, head, 16);
    if (t->dyn && t->dyn < m->pages)
        memcpy(fake_nt_page(t->dyn), "\0\0\0\xBD", 4);
    if (t->cfg) {
        memcpy(fake_nt_page(t->cfg), "\4\0\0\xFF", 4);
        memcpy(fake_nt_page(t->cfg + 1u), "\0\0\0\0", 4);
    }
    if (type == NT_ULC) {
        memcpy(fake_nt_page(42), "\x30\0\0\0", 4);
        memset(fake_nt_page(43), 0, 4);
    }
    if (t->pwd) {
        memset(fake_nt_page(t->pwd), 0xFF, 4);
        memset(fake_nt_page(t->pwd + 1u), 0, 4);
    }
    fake_card.present = true;
    fake_card.side = side;
    fake_card.uid_len = 7;
    memcpy(fake_card.uid, uid, 7);
    fake_card.atqa[0] = 0x44;
    fake_card.atqa[1] = 0;
    fake_card.sak = 0;
    fake_card.sectors = 0;
}

void fake_changeable(nt_type_t type, uint8_t kind, uint32_t side)
{
    static const uint8_t uid[7] = {0x04, 0xC1, 0xC2, 0xC3, 0xC4, 0xC5, 0xC6};
    static const uint8_t direct[10] = {0x0A, 0x78, 0x00, 0x81, 0x02, 0xDB, 0xA0, 0xC1, 0x19, 0x40};
    fake_nt_t *m = &fake_nt;

    fake_ntag(type, side);
    m->kind = kind;
    memcpy(fake_card.uid, uid, 7);
    if (kind == FAKE_UL5) {
        fake_card.uid[0] = 0xAA;
        fake_card.uid[1] = 0x55;
        memset(m->signature, 0, sizeof m->signature);
        m->has_signature = true;
    }
    const uint8_t *u = fake_card.uid;
    uint8_t head[9] = {u[0], u[1], u[2], (uint8_t)(0x88 ^ u[0] ^ u[1] ^ u[2]), u[3], u[4], u[5], u[6],
                       (uint8_t)(u[3] ^ u[4] ^ u[5] ^ u[6])};
    memcpy(m->mem, head, 9);
    if (kind == FAKE_DIRECT) {
        memcpy(m->rats, direct, m->rats_len = 10);
    } else if (kind == FAKE_USCUID) {
        uint8_t c[16] = {0x85, 0, 0, 0xA0, 0, 0, 0x0A, 0};
        memcpy(c + 8, m->version, 8);
        memcpy(m->rats, c, m->rats_len = 16);
    } else if (kind == FAKE_PWD) {
        static const uint8_t pwd[4] = {0xB6, 0xAA, 0x55, 0x8D};
        memcpy(fake_nt_page(nt_types[type].pwd), pwd, 4);
    }
}

bool fake_nt_bcc(uint32_t level, uint8_t *bcc)
{
    if (!fake_nt.on || !fake_nt.kind)
        return false;
    *bcc = fake_nt.mem[level ? 8 : 3];
    return true;
}

/* does the tag take pages 0 and 1 now */
static bool uid_open(void)
{
    switch (fake_nt.kind) {
    case FAKE_DIRECT:
    case FAKE_USCUID:
    case FAKE_21X:
        return true;
    case FAKE_PWD:
        return fake_nt.authed;
    case FAKE_GEN1A:
    case FAKE_GEN1B:
        return fake_nt.woken;
    case FAKE_UL5:
        return !fake_nt.used;
    default:
        return false;
    }
}

void fake_nt_wake(void)
{
    fake_nt.authed = false;
}

bool fake_nt_harmless(const uint8_t *f, uint32_t n)
{
    if (!fake_nt.on && fake_card.sak)
        return false;
    if (n == 1)
        return f[0] == 0x60;
    if (n == 5)
        return f[0] == 0x1B;
    return n == 2 && ((f[0] == 0x39 && f[1] <= 2) || (f[0] == 0x3C && !f[1]) || (f[0] == 0x1A && !f[1]) ||
                      (f[0] == 0xE0 && f[1] == 0x50));
}

/* the first page that needs the password; past the end: none */
static uint32_t auth0(void)
{
    const nt_info_t *t = &nt_types[fake_nt.type];

    if (fake_nt.type == NT_ULC)
        return fake_nt_page(42)[0];
    return t->cfg ? fake_nt_page(t->cfg)[3] : 255u;
}

static uint32_t access_byte(void)
{
    const nt_info_t *t = &nt_types[fake_nt.type];

    return t->cfg ? fake_nt_page(t->cfg + 1u)[0] : 0;
}

static bool protected_read(uint32_t page)
{
    if (fake_nt.type == NT_ULC)
        return page >= 44 || (page >= auth0() && !(fake_nt_page(43)[0] & 1));
    return (access_byte() & 0x80) && !fake_nt.authed && page >= auth0();
}

static bool locked(uint32_t page)
{
    const uint8_t *l = fake_nt.mem + 10;
    uint32_t dyn = nt_types[fake_nt.type].dyn;

    if (fake_nt.locked_all)
        return true;
    if (page >= 3 && page < 8)
        return l[0] >> page & 1;
    if (page >= 8 && page < 16)
        return l[1] >> (page - 8) & 1;
    return dyn && page >= 16 && page < dyn && (fake_nt_page(dyn)[0] || fake_nt_page(dyn)[1]);
}

static int bytes(uint8_t *out, uint32_t *bits, const uint8_t *p, uint32_t n)
{
    memcpy(out, p, n);
    if (fake_nt.garble && !(++fake_nt.answers % fake_nt.garble))
        n--; /* an answer of the wrong length */
    *bits = 8 * n;
    return 1;
}

static int four(uint8_t *out, uint32_t *bits, uint8_t value)
{
    out[0] = value;
    *bits = 4;
    return 1;
}

static int write_page(uint32_t page, const uint8_t *d, uint8_t *out, uint32_t *bits, bool *deaf, bool *programs)
{
    const nt_info_t *t = &nt_types[fake_nt.type];
    uint8_t *p = fake_nt_page(page);

    if (page >= fake_nt.pages || (page < 2 && !uid_open()) || (page >= auth0() && !fake_nt.authed) ||
        locked(page) || (int)page == fake_nt.refuse_page) {
        *deaf = true;
        return four(out, bits, 0);
    }
    fake_nt.page_writes++;
    *programs = true;
    if ((int)page == fake_nt.tear_page) {
        fake_nt.tear_page = -1;
        memcpy(p, d, 2);
        fake_card.present = false;
        return 0;
    }
    if ((int)page == fake_nt.lie_page)
        return four(out, bits, 0x0A);
    if (page < 3 && uid_open()) {
        fake_nt.uid_writes++;
        if (!page && fake_nt.kind == FAKE_UL5)
            fake_nt.used = true;
    }
    if (page == 2) {
        p[2] |= d[2];
        p[3] |= d[3];
        if (fake_nt.kind)
            memcpy(p, d, 2);
    } else if (page == 3 || (t->dyn && page == t->dyn)) {
        for (uint32_t i = 0; i < 4; i++)
            p[i] |= d[i];
    } else {
        memcpy(p, d, 4);
    }
    if (page < 2) /* the UID it answers with */
        memcpy(fake_card.uid + 3 * page, p, page ? 4 : 3);
    return four(out, bits, 0x0A);
}

int fake_nt_command(const uint8_t *f, uint32_t n, uint8_t *out, uint32_t *bits, bool *deaf, bool *programs)
{
    fake_nt_t *m = &fake_nt;
    const nt_info_t *t = &nt_types[m->type];

    *deaf = false;
    *programs = false;
    if (n == 1 && f[0] == 0x60 && m->has_version)
        return bytes(out, bits, m->version, 8);
    if (n == 2 && f[0] == 0x30 && f[1] >= 0xF0 && m->kind == FAKE_21X) {
        uint8_t d[16] = {0};
        if (f[1] == 0xFC)
            d[0] = m->type == NT_215 ? 1 : m->type == NT_216 ? 2 : 0;
        return bytes(out, bits, d, 16);
    }
    if (n == 2 && f[0] == 0x30) {
        uint32_t page = f[1], limit = m->pages;
        if (page >= m->pages || protected_read(page)) {
            *deaf = true;
            return four(out, bits, 0);
        }
        uint8_t d[16];
        if (protected_read(m->pages - 1u))
            limit = m->type == NT_ULC ? (auth0() < 44 && !(fake_nt_page(43)[0] & 1) ? auth0() : 44) : auth0();
        for (uint32_t i = 0; i < 4; i++) {
            uint32_t q = page + i < limit ? page + i : page + i - limit;
            if (t->pwd && (q == t->pwd || q == t->pwd + 1u))
                memset(d + 4 * i, 0, 4);
            else
                memcpy(d + 4 * i, fake_nt_page(q), 4);
        }
        return bytes(out, bits, d, 16);
    }
    if (n == 6 && f[0] == 0xA2)
        return write_page(f[1], f + 2, out, bits, deaf, programs);
    if (n == 5 && f[0] == 0x1B && t->pwd) {
        uint32_t limit = access_byte() & 7;
        m->auths++;
        m->limited += limit != 0;
        if (limit && m->failed >= limit) {
            *deaf = true;
            return four(out, bits, 4);
        }
        if (memcmp(f + 1, fake_nt_page(t->pwd), 4)) {
            m->wrong++;
            m->failed++;
            *deaf = true;
            return four(out, bits, 0);
        }
        m->failed = 0;
        m->authed = true;
        return bytes(out, bits, fake_nt_page(t->pwd + 1u), 2);
    }
    if (n == 2 && f[0] == 0x39) {
        bool ok = (t->flags & NT_CNT3 && f[1] <= 2) ||
                  (t->flags & NT_CNT1 && f[1] == 2 && (access_byte() & 0x10) && (!(access_byte() & 8) || m->authed));
        if (ok) {
            uint8_t d[3] = {(uint8_t)m->counter[f[1]], (uint8_t)(m->counter[f[1]] >> 8), (uint8_t)(m->counter[f[1]] >> 16)};
            return bytes(out, bits, d, 3);
        }
        *deaf = true;
        return four(out, bits, 0);
    }
    if (n == 2 && f[0] == 0x3C && !f[1] && m->has_signature)
        return bytes(out, bits, m->signature, 32);
    if (n == 2 && f[0] == 0x1A && !f[1] && m->ulc_answers) {
        static const uint8_t a[9] = {0xAF, 1, 2, 3, 4, 5, 6, 7, 8};
        return bytes(out, bits, a, 9);
    }
    if (n == 2 && f[0] == 0xE0 && m->rats_len)
        return bytes(out, bits, m->rats, m->rats_len);
    *deaf = true;
    return 0;
}
