#include "episode.h"

static int finish(dw_risk *risk, dw_episode *out, uint32_t end, int interrupted)
{
    *out = risk->current;
    out->duration_ms = end - out->start_ms;
    out->flags = DW_VALID_BITS | (interrupted ? DW_INTERRUPTED : 0);
    risk->active = risk->clearing = 0;
    return DW_FINISHED;
}

int dw_risk_step(dw_risk *risk, uint32_t now, int32_t margin, uint8_t valid,
                 dw_episode *finished)
{
    if (valid != DW_VALID_BITS) {
        risk->condition = DW_DEGRADED;
        return risk->active ? finish(risk, finished, risk->last_valid, 1) : DW_NO_EVENT;
    }
    risk->last_valid = now;
    if (risk->active) {
        if (margin < 0 && (uint32_t)-margin > risk->current.peak_cC)
            risk->current.peak_cC = (uint32_t)-margin;
        risk->current.duration_ms = now - risk->current.start_ms;
        if (margin < 100) {
            risk->clearing = 0;
        } else if (!risk->clearing) {
            risk->clearing = 1;
            risk->safe_since = now;
        } else if (now - risk->safe_since >= 5000) {
            risk->condition = margin >= 300 ? DW_DRY : DW_APPROACH;
            return finish(risk, finished, now, 0);
        }
        return DW_NO_EVENT;
    }
    if (margin <= 0) {
        risk->active = 1;
        risk->current = (dw_episode){0, now, 0, (uint32_t)-margin, DW_VALID_BITS | DW_OPEN};
        risk->condition = DW_RISK;
        return DW_STARTED;
    }
    if (margin <= 200) risk->condition = DW_APPROACH;
    else if (margin >= 300 || risk->condition == DW_DEGRADED) risk->condition = DW_DRY;
    return DW_NO_EVENT;
}
