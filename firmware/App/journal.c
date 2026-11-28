#include "journal.h"
#include <string.h>

#define DEW_MAGIC UINT32_C(0x31574544)
#define COMMITTED UINT32_C(0x4b4f5744)
enum { CRC_OFFSET = 28, MARK_OFFSET = 508 };

static uint32_t get32(const uint8_t *p)
{
    return p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static void put32(uint8_t *p, uint32_t v)
{
    for (unsigned i = 0; i < 4; i++, v >>= 8) p[i] = (uint8_t)v;
}

static uint32_t crc32(const uint8_t *p)
{
    uint32_t crc = UINT32_MAX;
    for (unsigned i = 0; i < CRC_OFFSET; i++) {
        crc ^= p[i];
        for (unsigned bit = 0; bit < 8; bit++)
            crc = (crc >> 1) ^ (UINT32_C(0xedb88320) & (0u - (crc & 1u)));
    }
    return ~crc;
}

int dw_record_read(const uint8_t *p, dw_record *r)
{
    if (get32(p) != DEW_MAGIC || get32(p + MARK_OFFSET) != (COMMITTED ^ get32(p + 4)) ||
        get32(p + CRC_OFFSET) != crc32(p)) return 0;
    *r = (dw_record){get32(p + 4), {get32(p + 8), get32(p + 12),
        get32(p + 16), get32(p + 20), get32(p + 24)}};
    return r->episode.id != 0 && r->sequence != 0 &&
        (r->episode.flags & ~31u) == 0;
}

void dw_record_write(uint8_t *p, const dw_record *r)
{
    memset(p, 0xff, 512);
    put32(p, DEW_MAGIC);
    put32(p + 4, r->sequence);
    put32(p + 8, r->episode.id);
    put32(p + 12, r->episode.start_ms);
    put32(p + 16, r->episode.duration_ms);
    put32(p + 20, r->episode.peak_cC);
    put32(p + 24, r->episode.flags);
    put32(p + CRC_OFFSET, crc32(p));
    put32(p + MARK_OFFSET, COMMITTED ^ r->sequence);
}

static int newer(uint32_t a, uint32_t b)
{
    return !b || (int32_t)(a - b) > 0;
}

static void remember(dw_journal *j, const dw_record *r, unsigned slot)
{
    if (slot >= 64) {
        if (!(r->episode.flags & DW_OPEN) || !newer(r->sequence, j->open.sequence)) return;
        j->open = *r;
        j->open_slot = slot & 1u;
    } else {
        unsigned i = slot / 2;
        if ((r->episode.flags & DW_OPEN) || (r->episode.id - 1) % DW_JOURNAL_COUNT != i ||
            !newer(r->sequence, j->closed[i].sequence)) return;
        j->closed[i] = *r;
        j->slots = (j->slots & ~(1u << i)) | ((slot & 1u) << i);
    }
    if (newer(r->sequence, j->sequence)) j->sequence = r->sequence;
    if (newer(r->episode.id, j->latest_id)) j->latest_id = r->episode.id;
}

int dw_journal_submit(dw_journal *j, const dw_episode *e)
{
    if (!j->complete || j->phase || !e->id) return 0;
    uint32_t seq = j->sequence + 1;
    if (!seq) seq = 1;
    j->pending = (dw_record){seq, *e};
    unsigned i = (e->id - 1) % DW_JOURNAL_COUNT;
    j->target = e->flags & DW_OPEN ? 64u + (j->open_slot ^ 1u)
        : 2u * i + (((j->slots >> i) & 1u) ^ 1u);
    j->phase = 1;
    return 1;
}

int dw_journal_plan(dw_journal *j,uint32_t *sector,int *write)
{
    if(!j->complete){*sector=DW_JOURNAL_FIRST+j->scan;*write=0;return 1;}
    if(!j->phase)return 0;
    *sector=DW_JOURNAL_FIRST+j->target;*write=j->phase==1;
    if(*write)dw_record_write(j->bytes,&j->pending);
    return 1;
}

int dw_journal_complete_io(dw_journal *j,int success)
{
    dw_record rec;
    if (!j->complete) {
        unsigned slot = j->scan++;
        if (!success) j->errors++;
        else if (dw_record_read(j->bytes, &rec)) remember(j, &rec, slot);
        j->complete = j->scan == DW_JOURNAL_SECTORS;
        return DW_STORE_SCAN;
    }
    if (!j->phase) return DW_STORE_IDLE;
    if (j->phase == 1) {
        if (success) {
            j->phase = 2;
            return DW_STORE_WROTE;
        }
    } else if (success && dw_record_read(j->bytes, &rec) &&
               !memcmp(&rec, &j->pending, sizeof(rec))) {
        remember(j, &rec, j->target);
        j->phase = 0;
        return DW_STORE_COMMIT;
    }
    j->errors++;
    j->phase = 0;
    return DW_STORE_ERROR;
}

int dw_journal_step(dw_journal *j, void *ctx, dw_sector_io read, dw_sector_io write)
{
    uint32_t sector;int is_write;
    if(!dw_journal_plan(j,&sector,&is_write))return DW_STORE_IDLE;
    int success=(is_write?write:read)(ctx,sector,j->bytes);
    return dw_journal_complete_io(j,success);
}

unsigned dw_journal_export(const dw_journal *j, dw_episode out[DW_JOURNAL_COUNT])
{
    unsigned n = 0;
    for (unsigned i = 0; i < DW_JOURNAL_COUNT; i++) {
        if (!j->closed[i].sequence) continue;
        dw_episode e = j->closed[i].episode;
        unsigned pos = n++;
        while (pos && newer(out[pos - 1].id, e.id)) {
            out[pos] = out[pos - 1];
            pos--;
        }
        out[pos] = e;
    }
    return n;
}
