#ifndef DEWWINDOW_EPISODE_H
#define DEWWINDOW_EPISODE_H
#include <stdint.h>

typedef enum { DW_DEGRADED, DW_DRY, DW_APPROACH, DW_RISK } dw_condition;
enum { DW_VALID_BITS = 7, DW_INTERRUPTED = 8, DW_OPEN = 16 };
typedef struct {
    uint32_t id, start_ms, duration_ms, peak_cC, flags;
} dw_episode;
typedef struct {
    dw_episode current;
    uint32_t safe_since, last_valid;
    dw_condition condition;
    uint8_t active, clearing;
} dw_risk;
enum { DW_NO_EVENT, DW_STARTED, DW_FINISHED };
int dw_risk_step(dw_risk *, uint32_t now, int32_t margin_cC, uint8_t validity,
                 dw_episode *finished);
#endif
