#include "dw_events.h"
#include "sensors.h"
#include "fixed_math.h"
typedef struct {
    QActive super;
    QTimeEvt period, timeout;
    uint32_t sum, started_us, planned_ms, next_ms, missed;
    uint8_t count;
} Ntc;
static Ntc ntc;
QActive * const AO_Ntc = &ntc.super;
static QState initial(Ntc *, QEvt const *);
static QState idle(Ntc *, QEvt const *);
static QState sampling(Ntc *, QEvt const *);
static void publish(Ntc *me, uint8_t error) {
    SensorEvt *e = Q_NEW(SensorEvt, NTC_VALUE_SIG);
    int32_t value = 0;
    if (!error&&!dw_fixed_ntc((uint16_t)(me->sum / 8u), &value))error=DW_RANGE;
    e->kind = 0; e->error = error;
    e->raw = (uint16_t)(me->sum / 8u);
    e->first = value; e->second = 0;
    e->started_us = me->started_us; e->completed_us = dw_now_us();
    e->ms = dw_now_ms();
    e->planned_ms=me->planned_ms;e->missed=me->missed;
    dw_adc_marker(0);
    QACTIVE_PUBLISH(&e->super, me);
}
static QState initial(Ntc *me, QEvt const *e) {
    (void)e;
    me->next_ms=dw_now_ms()+1U;
    QTimeEvt_armX(&me->period, 1, 250U * DW_TICK_HZ / 1000U);
    return Q_TRAN(&idle);
}
static QState idle(Ntc *me, QEvt const *e) {
    switch (e->sig) {
    case SAMPLE_TIMEOUT_SIG:
        (void)QTimeEvt_wasDisarmed(&me->timeout);return Q_HANDLED();
    case SAMPLE_SIG:
        me->planned_ms=me->next_ms;me->next_ms+=250U;
        me->sum = me->count = 0; me->started_us = dw_now_us();
        dw_adc_marker(1);
        QTimeEvt_armX(&me->timeout, 20U * DW_TICK_HZ / 1000U, 0);
        dw_adc_begin();
        return Q_TRAN(&sampling);
    default: return Q_SUPER(&QHsm_top);
    }
}
static QState sampling(Ntc *me, QEvt const *e) {
    switch (e->sig) {
    case SAMPLE_SIG:me->missed++;me->next_ms+=250U;return Q_HANDLED();
    case ADC_DONE_SIG:
        me->sum += ((SensorEvt const *)e)->raw;
        if (++me->count < 8u) { dw_adc_begin(); return Q_HANDLED(); }
        (void)QTimeEvt_disarm(&me->timeout);
        publish(me, DW_OK);
        return Q_TRAN(&idle);
    case SAMPLE_TIMEOUT_SIG:
        if(!QTimeEvt_wasDisarmed(&me->timeout) || QTimeEvt_getCtr(&me->timeout)!=0U)return Q_HANDLED();
        dw_adc_cancel(); publish(me, DW_TIMEOUT);
        return Q_TRAN(&idle);
    default: return Q_SUPER(&QHsm_top);
    }
}
void dw_ntc_ctor(void) {
    QActive_ctor(&ntc.super, Q_STATE_CAST(&initial));
    QTimeEvt_ctorX(&ntc.period, &ntc.super, SAMPLE_SIG, 0);
    QTimeEvt_ctorX(&ntc.timeout, &ntc.super, SAMPLE_TIMEOUT_SIG, 0);
}
