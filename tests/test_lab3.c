#include "episode.h"
#include "journal.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

static uint8_t sectors[DW_JOURNAL_SECTORS][512];
static unsigned cut_after = 512;

static int get(void *ctx, uint32_t n, uint8_t *p)
{
    (void)ctx;
    assert(n >= DW_JOURNAL_FIRST && n < DW_JOURNAL_FIRST + DW_JOURNAL_SECTORS);
    memcpy(p, sectors[n - DW_JOURNAL_FIRST], 512);
    return 1;
}

static int put(void *ctx, uint32_t n, uint8_t *p)
{
    (void)ctx;
    assert(n >= DW_JOURNAL_FIRST && n < DW_JOURNAL_FIRST + DW_JOURNAL_SECTORS);
    memcpy(sectors[n - DW_JOURNAL_FIRST], p, cut_after);
    return cut_after == 512;
}

static void scan(dw_journal *j)
{
    memset(j, 0, sizeof(*j));
    for (unsigned i = 0; i < DW_JOURNAL_SECTORS; i++)
        assert(dw_journal_step(j, 0, get, put) == DW_STORE_SCAN);
    assert(j->complete && j->errors == 0);
}

static void commit(dw_journal *j, dw_episode e)
{
    assert(dw_journal_submit(j,&e));
    assert(dw_journal_step(j,0,get,put) == DW_STORE_WROTE);
    assert(dw_journal_step(j,0,get,put) == DW_STORE_COMMIT);
}

static void thresholds(void)
{
    dw_risk r = {0};
    dw_episode e;
    const uint32_t t = UINT32_MAX - 2500u;
    assert(dw_risk_step(&r,t-4,300,7,&e) == DW_NO_EVENT && r.condition == DW_DRY);
    assert(dw_risk_step(&r,t-3,201,7,&e) == DW_NO_EVENT && r.condition == DW_DRY);
    assert(dw_risk_step(&r,t-2,200,7,&e) == DW_NO_EVENT && r.condition == DW_APPROACH);
    assert(dw_risk_step(&r,t-1,299,7,&e) == DW_NO_EVENT && r.condition == DW_APPROACH);
    assert(dw_risk_step(&r,t,0,7,&e) == DW_STARTED && r.condition == DW_RISK);
    r.current.id = 17;
    assert(dw_risk_step(&r,t+500,-231,7,&e) == DW_NO_EVENT);
    assert(dw_risk_step(&r,t+600,100,7,&e) == DW_NO_EVENT);
    assert(dw_risk_step(&r,t+3200,99,7,&e) == DW_NO_EVENT);
    assert(dw_risk_step(&r,t+3300,100,7,&e) == DW_NO_EVENT);
    assert(dw_risk_step(&r,t+8299,100,7,&e) == DW_NO_EVENT);
    assert(dw_risk_step(&r,t+8300,100,7,&e) == DW_FINISHED);
    assert(e.duration_ms == 8300 && e.peak_cC == 231 && e.id == 17 && e.flags == 7);
    assert(dw_risk_step(&r,t+9000,-110,7,&e) == DW_STARTED);
    assert(dw_risk_step(&r,t+9250,-130,7,&e) == DW_NO_EVENT);
    assert(dw_risk_step(&r,t+9500,-100,3,&e) == DW_FINISHED);
    assert(e.duration_ms == 250 && e.flags == (7|DW_INTERRUPTED) && r.condition == DW_DEGRADED);
    assert(dw_risk_step(&r,t+9750,400,3,&e) == DW_NO_EVENT && r.condition == DW_DEGRADED);
    assert(dw_risk_step(&r,t+10000,400,7,&e) == DW_NO_EVENT && r.condition == DW_DRY);
    puts("Risk: exact thresholds, hysteresis restart, uint32 wrap and interrupted duration passed");
}

static void retention_and_torn_writes(void)
{
    static dw_journal j, boot;
    dw_episode out[32];
    memset(sectors,0xff,sizeof(sectors));
    scan(&j);
    for (unsigned id=1; id<=40; id++) commit(&j,(dw_episode){id,id*100,7200,180,7});
    assert(dw_journal_export(&j,out) == 32 && out[0].id == 9 && out[31].id == 40);
    scan(&boot);
    assert(dw_journal_export(&boot,out) == 32 && out[0].id == 9 && out[31].id == 40);
    for (unsigned stage=0; stage<4; stage++) {
        for (unsigned repeat=0; repeat<10; repeat++) {
            unsigned slot = ((j.slots >> 8) & 1u) ^ 1u;
            uint8_t saved[512];
            memcpy(saved,sectors[16+slot],512);
            cut_after = stage < 2 ? 0 : stage == 2 ? 1 + 43*repeat : 508;
            assert(dw_journal_submit(&j,&(dw_episode){41,200000,7100,240,7}));
            assert(dw_journal_step(&j,0,get,put) == DW_STORE_ERROR);
            scan(&boot);
            assert(dw_journal_export(&boot,out) == 32);
            assert(out[0].id == 9 && out[31].id == 40);
            memcpy(sectors[16+slot],saved,512);
        }
    }
    cut_after = 512;
    commit(&j,(dw_episode){41,200000,3000,240,7|DW_OPEN});
    scan(&boot);
    assert(boot.open.episode.id == 41 && boot.open.episode.duration_ms == 3000);
    assert(boot.open.episode.flags & DW_OPEN);
    commit(&boot,(dw_episode){41,200000,3000,240,7|DW_INTERRUPTED});
    scan(&j);
    assert(dw_journal_export(&j,out) == 32 && out[0].id == 10 && out[31].id == 41);
    assert(out[31].flags & DW_INTERRUPTED);
    puts("Journal: 40 writes, last 32 after reset, 40 torn-write cases and interrupted record passed");
}

int main(void)
{
    thresholds();
    retention_and_torn_writes();
    return 0;
}
