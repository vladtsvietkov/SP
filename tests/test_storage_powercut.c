#include "sd.h"
#include "journal.h"
#ifdef DW_TEST_ASYNC
#include "sd_async.h"
#endif
#include <assert.h>
#include <stdio.h>
#include <string.h>

#include "fixtures/fake_sd_bytebus.h"

static unsigned ms(void *ctx) { return ((card *)ctx)->now++; }
#ifndef DW_TEST_ASYNC
static int read_sector(void *ctx, unsigned sector, unsigned char *b)
{ return sd_read(ctx, sector, b); }
static int write_sector(void *ctx, unsigned sector, unsigned char *b)
{ return sd_write(ctx, sector, b); }
#else
static int transaction(void *ctx,unsigned sector,unsigned char *b,unsigned op)
{
    dw_sd *sd=ctx;card *c=sd->ctx;
    dw_sd_async d={.high_capacity=1};dw_sd_action a;
    unsigned char rx[24];unsigned n=0;
    dw_sd_begin(&d,op,sector,b,c->now);
    for(unsigned budget=0;budget<4096;budget++){
        if(!dw_sd_advance(&d,c->now,rx,n,&a))return d.success;
        if(a.cs>=0)cs(c,a.cs);
        c->now+=a.delay_ms;n=a.length;assert(n&&n<=sizeof(rx));
        for(unsigned i=0;i<n;i++)rx[i]=byte(c,a.tx[i]);
    }
    assert(!"async transaction did not terminate");return 0;
}
static int read_sector(void *ctx,unsigned sector,unsigned char *b)
{return transaction(ctx,sector,b,DW_SD_READ);}
static int write_sector(void *ctx,unsigned sector,unsigned char *b)
{return transaction(ctx,sector,b,DW_SD_WRITE);}
#endif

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
