#ifndef DEWWINDOW_JOURNAL_H
#define DEWWINDOW_JOURNAL_H
#include "episode.h"
#include <stdint.h>

enum { DW_JOURNAL_FIRST = 2048, DW_JOURNAL_COUNT = 32, DW_JOURNAL_SECTORS = 66 };
typedef int (*dw_sector_io)(void *, uint32_t, uint8_t *);
typedef struct { uint32_t sequence; dw_episode episode; } dw_record;
typedef struct {
    dw_record closed[DW_JOURNAL_COUNT], open, pending;
    uint32_t sequence, latest_id, errors;
    uint32_t slots;
    uint8_t scan, phase, target, open_slot, complete;
    uint8_t bytes[512];
} dw_journal;
enum { DW_STORE_IDLE, DW_STORE_SCAN, DW_STORE_WROTE, DW_STORE_COMMIT, DW_STORE_ERROR };
int dw_record_read(const uint8_t *, dw_record *);
void dw_record_write(uint8_t *, const dw_record *);
int dw_journal_submit(dw_journal *, const dw_episode *);
int dw_journal_step(dw_journal *, void *, dw_sector_io read, dw_sector_io write);
int dw_journal_plan(dw_journal *,uint32_t *sector,int *write);
int dw_journal_complete_io(dw_journal *,int success);
unsigned dw_journal_export(const dw_journal *, dw_episode out[DW_JOURNAL_COUNT]);
#endif
