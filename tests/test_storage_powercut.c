#include "sd.h"
#include "journal.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

/* Initialized SDHC byte-bus model. Media programming during busy is explicitly
 * evaluated both as rollback and as a fully programmed sector; this is not an
 * electrical/FTL model. The real sd.c and journal.c execute every transaction. */
typedef struct {
    unsigned char media[66][512], reply[520], frame[6], old_sector[512];
    unsigned head, tail, pos, writing, payload, sector, busy_reads;
    unsigned phase, cut_at, rollback, armed, powered_off, cut_observed;
    unsigned selected, accepted;
    unsigned now;
} card;

static void cut(card *c)
{
    c->powered_off = c->cut_observed = 1;
    if (c->phase == 3 && c->rollback)
        memcpy(c->media[c->sector], c->old_sector, 512);
}

static void queue(card *c, unsigned char b)
{
    assert(c->tail < sizeof(c->reply));
    c->reply[c->tail++] = b;
}

static unsigned char byte(void *ctx, unsigned char b)
{
    card *c = ctx;
    c->now++;
    if (c->powered_off) return 0;
    if (c->head < c->tail) return c->reply[c->head++];
    c->head = c->tail = 0;
    if (!c->selected) return 255;
    if (c->accepted) {
        c->busy_reads++;
        if (c->armed && c->phase == 3 && c->busy_reads == c->cut_at) {
            cut(c);
            return 0;
        }
        if (c->busy_reads < 12) return 0;
        c->accepted = 0;
        return 255;
    }
    if (c->writing == 1) {
        if (b == 255) return 255;
        assert(b == 254);
        if (c->armed && c->phase == 1) { cut(c); return 0; }
        c->writing = 2;
        c->payload = 0;
        return 255;
    }
    if (c->writing == 2) {
        if (c->payload < 512) {
            c->media[c->sector][c->payload++] = b;
            if (c->armed && c->phase == 2 && c->payload == c->cut_at) cut(c);
        } else if (c->payload++ == 513) {
            c->writing = 0;
            c->accepted = 1;
            c->busy_reads = 0;
            queue(c, 5);
        }
        return 255;
    }
    if (!c->pos && (b & 0xc0) != 0x40) return 255;
    c->frame[c->pos++] = b;
    if (c->pos == 6) {
        c->pos = 0;
        unsigned cmd = c->frame[0] & 63;
        unsigned sector = ((unsigned)c->frame[1] << 24) |
            ((unsigned)c->frame[2] << 16) | (c->frame[3] << 8) | c->frame[4];
        assert((cmd == 17 || cmd == 24) && sector >= 2048 && sector < 2114);
        c->sector = sector - 2048;
        if (cmd == 24) {
            memcpy(c->old_sector, c->media[c->sector], 512);
            if (c->armed && c->phase == 0) { cut(c); return 0; }
            c->writing = 1;
        }
        queue(c, 0);
        if (cmd == 17) {
            queue(c, 254);
            for (unsigned i = 0; i < 512; i++) queue(c, c->media[c->sector][i]);
            queue(c, 255);
            queue(c, 255);
        }
    }
    return 255;
}

static void cs(void *ctx, int high)
{
    card *c = ctx;
    c->selected = !high;
    if (high) c->pos = 0;
}
static unsigned ms(void *ctx) { return ((card *)ctx)->now++; }
static int read_sector(void *ctx, unsigned sector, unsigned char *b)
{ return sd_read(ctx, sector, b); }
static int write_sector(void *ctx, unsigned sector, unsigned char *b)
{ return sd_write(ctx, sector, b); }

static void scan(dw_journal *j, dw_sd *sd)
{
    memset(j, 0, sizeof(*j));
    for (unsigned i = 0; i < 66; i++)
        assert(dw_journal_step(j, sd, read_sector, write_sector) == DW_STORE_SCAN);
    assert(j->complete && !j->errors);
}

int main(void)
{
    static card c, seed;
    dw_journal j, boot;
    dw_sd sd = {&c, byte, cs, ms, 1};
    memset(c.media, 255, sizeof(c.media));
    scan(&j, &sd);
    for (unsigned id = 1; id <= 40; id++) {
        dw_episode e = {id, id * 100, 7200, 180, 7};
        assert(dw_journal_submit(&j, &e));
        assert(dw_journal_step(&j, &sd, read_sector, write_sector) == DW_STORE_WROTE);
        assert(dw_journal_step(&j, &sd, read_sector, write_sector) == DW_STORE_COMMIT);
    }
    seed = c;
    static const char *names[] = {"CMD24", "token", "payload", "busy"};
    for (unsigned phase = 0; phase < 4; phase++) {
        for (unsigned repeat = 0; repeat < 10; repeat++) {
            c = seed;
            scan(&j, &sd);
            dw_episode e = {41, 200000, 7100, 240, 7};
            assert(dw_journal_submit(&j, &e));
            unsigned old_slot = j.target ^ 1u;
            unsigned char previous[512];
            memcpy(previous, c.media[old_slot], 512);
            c.phase = phase;
            c.cut_at = phase == 0 ? 6 : phase == 1 ? 1 :
                phase == 2 ? 1 + 43 * repeat : repeat + 1;
            c.rollback = !(repeat & 1u);
            c.armed = 1;
            assert(dw_journal_step(&j, &sd, read_sector, write_sector) == DW_STORE_ERROR);
            assert(c.cut_observed && c.powered_off);
            assert(!memcmp(previous, c.media[old_slot], 512));
            dw_record old;
            assert(dw_record_read(c.media[old_slot], &old) && old.episode.id == 9);
            c.powered_off = c.armed = c.writing = c.accepted = c.selected = 0;
            c.pos = c.head = c.tail = 0;
            scan(&boot, &sd);
            dw_episode out[32];
            assert(dw_journal_export(&boot, out) == 32);
            unsigned latest = phase == 3 && !c.rollback ? 41 : 40;
            assert(out[0].id == latest - 31 && out[31].id == latest);
            printf("powercut phase=%s repeat=%u cut_at=%u busy_model=%s previous9_crc=valid recovered=%u..%u\n",
                   names[phase], repeat + 1, c.cut_at,
                   phase == 3 ? (c.rollback ? "rollback" : "fully_programmed") : "prefix",
                   out[0].id, out[31].id);
        }
    }
    puts("Storage powercut: 40 byte-bus cuts, 10 per CMD24/token/payload/busy; previous committed sector survives");
}
