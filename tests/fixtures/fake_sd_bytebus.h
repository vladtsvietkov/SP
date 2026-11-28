#ifndef DEW_FAKE_SD_BYTEBUS_H
#define DEW_FAKE_SD_BYTEBUS_H
#include <assert.h>
#include <string.h>
/* Initialized SDHC byte-bus model. Media programming during busy is explicitly
 * evaluated both as rollback and as a fully programmed sector; this is not an
 * electrical/FTL model. The real sd.c and journal.c execute every transaction. */
typedef struct {
    unsigned char media[66][512], reply[520], frame[6], old_sector[512];
    unsigned head, tail, pos, writing, payload, sector, busy_reads;
    unsigned phase, cut_at, rollback, armed, powered_off, cut_observed;
    unsigned selected, accepted, initialized;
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
        if(cmd==0){c->initialized=0;queue(c,1);return 255;}
        if(cmd==8){queue(c,1);queue(c,0);queue(c,0);queue(c,1);queue(c,0xaa);return 255;}
        if(cmd==55){queue(c,c->initialized?0:1);return 255;}
        if(cmd==41){c->initialized=1;queue(c,0);return 255;}
        if(cmd==58){queue(c,0);queue(c,0x40);queue(c,0);queue(c,0);queue(c,0);return 255;}
        if(cmd==16){queue(c,0);return 255;}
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

#endif
