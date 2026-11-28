#include "dw_events.h"
#include "sensors.h"
typedef struct { QActive super; QTimeEvt period, wake; uint32_t started,planned_ms,next_ms,missed; } Dht;
static Dht dht;
QActive * const AO_Dht = &dht.super;
static QState idle(Dht *,QEvt const *);
static QState starting(Dht *,QEvt const *);
static QState capturing(Dht *,QEvt const *);
static QState initial(Dht *me,QEvt const *e) {
    me->next_ms=dw_now_ms()+2500U;
    (void)e; QTimeEvt_armX(&me->period,2500U*DW_TICK_HZ/1000U,2500U*DW_TICK_HZ/1000U);
    return Q_TRAN(&idle);
}
static void result(Dht *me,SensorEvt const *raw,uint8_t error) {
    SensorEvt *e=Q_NEW(SensorEvt,DHT_VALUE_SIG);
    int32_t t=0,h=0;
    if (!error) error=dht_decode(raw->bytes,&t,&h);
    e->kind=2; e->first=t; e->second=h; e->error=error;
    e->started_us=me->started; e->completed_us=dw_now_us(); e->ms=dw_now_ms();
    e->planned_ms=me->planned_ms;e->missed=me->missed;
    QACTIVE_PUBLISH(&e->super,me);
}
static QState idle(Dht *me,QEvt const *e) {
    switch(e->sig) {
    case DHT_WAKE_SIG:
        (void)QTimeEvt_wasDisarmed(&me->wake);return Q_HANDLED();
    case SAMPLE_SIG:
        me->planned_ms=me->next_ms;me->next_ms+=2500U;
        me->started=dw_now_us(); dw_dht_low();
        QTimeEvt_armX(&me->wake,(2U*DW_TICK_HZ+999U)/1000U,0);
        return Q_TRAN(&starting);
    default:return Q_SUPER(&QHsm_top);
    }
}
static QState starting(Dht *me,QEvt const *e) {
    switch(e->sig) {
    case SAMPLE_SIG:me->missed++;me->next_ms+=2500U;return Q_HANDLED();
    case DHT_WAKE_SIG:
        if(!QTimeEvt_wasDisarmed(&me->wake) || QTimeEvt_getCtr(&me->wake)!=0U)return Q_HANDLED();
        dw_dht_release();
        QTimeEvt_armX(&me->wake,(10U*DW_TICK_HZ+999U)/1000U,0);
        return Q_TRAN(&capturing);
    default:return Q_SUPER(&QHsm_top);
    }
}
static QState capturing(Dht *me,QEvt const *e) {
    switch(e->sig) {
    case SAMPLE_SIG:me->missed++;me->next_ms+=2500U;return Q_HANDLED();
    case DHT_DONE_SIG:
        (void)QTimeEvt_disarm(&me->wake); dw_dht_cancel();
        result(me,(SensorEvt const *)e,((SensorEvt const *)e)->error);
        return Q_TRAN(&idle);
    case DHT_WAKE_SIG:
        if(!QTimeEvt_wasDisarmed(&me->wake) || QTimeEvt_getCtr(&me->wake)!=0U)return Q_HANDLED();
        dw_dht_cancel(); result(me,0,DW_TIMEOUT);
        return Q_TRAN(&idle);
    default:return Q_SUPER(&QHsm_top);
    }
}
void dw_dht_ctor(void) {
    QActive_ctor(&dht.super,Q_STATE_CAST(&initial));
    QTimeEvt_ctorX(&dht.period,&dht.super,SAMPLE_SIG,0);
    QTimeEvt_ctorX(&dht.wake,&dht.super,DHT_WAKE_SIG,0);
}
