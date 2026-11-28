#include "dw_events.h"
#include "fixed_math.h"
#include "episode.h"
#include <string.h>
typedef struct {
    QActive super; QTimeEvt tick;
    SnapshotEvt values;
    SensorStats sensors[3];
    dw_risk risk;
    uint32_t last_report,checkpoint_at,generation,lost_store;
    uint8_t valid_bits,previous_error[3];
} Controller;
/* Sensor array order is NTC, BMP, DHT. Keep the Lab 3/4 UART validity bits. */
static uint8_t const validity_bit[] = {2U, 4U, 1U};
static Controller controller;
QActive * const AO_Controller=&controller.super;
static QState monitoring(Controller *,QEvt const *);
static QState healthy(Controller *,QEvt const *);
static QState dry(Controller *,QEvt const *);
static QState approach(Controller *,QEvt const *);
static QState risk(Controller *,QEvt const *);
static QState degraded(Controller *,QEvt const *);
static QState initial(Controller *me,QEvt const *e) {
    (void)e;
    QActive_subscribe(&me->super,NTC_VALUE_SIG);
    QActive_subscribe(&me->super,BMP_VALUE_SIG);
    QActive_subscribe(&me->super,DHT_VALUE_SIG);
    QTimeEvt_armX(&me->tick,25U*DW_TICK_HZ/1000U,25U*DW_TICK_HZ/1000U);
    return Q_TRAN(&degraded);
}
static void snapshot(Controller *me,enum DwSignals sig) {
    SnapshotEvt *out=Q_NEW(SnapshotEvt,sig);
    QEvt header=out->super;*out=me->values;out->super=header;
    QACTIVE_POST(AO_Output,&out->super,me);
}
static void store(Controller *me,dw_episode const *episode) {
    StoreEvt *e;
    e=Q_NEW_X(StoreEvt,2,STORE_SIG);
    if(!e){me->lost_store++;return;}
    e->episode=*episode;e->requested_us=dw_now_us();e->generation=me->generation;
    if(!QACTIVE_POST_X(AO_Output,&e->super,0,me))me->lost_store++;
}
static QState evaluate(Controller *me) {
    SnapshotEvt *v=&me->values;
    uint32_t now=dw_now_ms();
    static uint32_t const age_limit[]={1000,3000,6000};
    uint8_t valid=me->valid_bits;
    for(unsigned i=0;i<3;i++)if(now-v->sampled[i]>age_limit[i])valid&=(uint8_t)~validity_bit[i];
    dw_fixed_result r={0};
    dw_eval_marker(1);
    if(!dw_fixed_dew(v->air_dC,v->humidity_dPct,v->surface_cC,v->pressure_Pa,valid,&r)&&valid==7)valid=0;
    if(valid==7){v->dew_cC=r.dew_cC;v->margin_cC=r.margin_cC;v->mixing_cg_kg=r.mixing_cg_kg;}
    dw_episode ended;
    dw_condition previous=me->risk.condition;
    int event=dw_risk_step(&me->risk,now,v->margin_cC,valid,&ended);
    if(event==DW_STARTED){
        if(!++me->generation)++me->generation;
        store(me,&me->risk.current);me->checkpoint_at=now;
    }else if(event==DW_FINISHED)store(me,&ended);
    else if(me->risk.active&&now-me->checkpoint_at>=1000U){store(me,&me->risk.current);me->checkpoint_at=now;}
    v->valid=valid;v->condition=(uint8_t)me->risk.condition;v->ms=now;
    dw_led(v->condition==DW_RISK || (v->condition==DW_APPROACH&&(now/500U)%2U==0) ||
           (v->condition==DW_DEGRADED&&(now/125U)%2U==0));
    dw_eval_marker(0);
    if(event||previous!=me->risk.condition)snapshot(me,STATE_SIG);
    if(now-me->last_report>=1000U){me->last_report=now;snapshot(me,SNAPSHOT_SIG);}
    switch(me->risk.condition) {
    case DW_DRY:return Q_TRAN(&dry);
    case DW_APPROACH:return Q_TRAN(&approach);
    case DW_RISK:return Q_TRAN(&risk);
    default:return Q_TRAN(&degraded);
    }
}
static QState monitoring(Controller *me,QEvt const *e) {
    switch(e->sig) {
    case CONTROLLER_QUERY_SIG: {
        CommandEvt const *c=(CommandEvt const *)e;
        if(c->text[0]=='s'||c->text[0]=='S'){
            for(unsigned i=0;i<3;i++){
                SensorStatsEvt *r=Q_NEW(SensorStatsEvt,SENSOR_STATS_SIG);
                r->values=me->sensors[i];r->kind=(uint8_t)i;
                QACTIVE_POST(AO_Output,&r->super,me);
            }
            return Q_HANDLED();
        }
        StatusEvt *reply=Q_NEW(StatusEvt,STATUS_VALUE_SIG);
        QEvt header=reply->values.super;reply->values=me->values;
        reply->values.super=header;reply->lf_us=((CommandEvt const *)e)->lf_us;
        QACTIVE_POST(AO_Output,&reply->values.super,me);return Q_HANDLED();
    }
    case NTC_VALUE_SIG:case BMP_VALUE_SIG:case DHT_VALUE_SIG: {
        SensorEvt const *s=(SensorEvt const *)e;unsigned i=s->kind;
        if(i>=3)return Q_HANDLED();
        SensorStats *m=&me->sensors[i];uint32_t duration=s->completed_us-s->started_us;
        if(!m->n||duration<m->duration_min)m->duration_min=duration;
        if(duration>m->duration_max)m->duration_max=duration;
        m->duration_sum+=duration;
        if(m->n){
            uint32_t gap=s->started_us-m->last_us;m->gap_sum+=gap;
            if(m->n==1||gap<m->gap_min)m->gap_min=gap;
            if(gap>m->gap_max)m->gap_max=gap;
        }
        int32_t late=(int32_t)(s->ms-duration/1000U-s->planned_ms);
        if(late>0&&(uint32_t)late>m->late_ms)m->late_ms=(uint32_t)late;
        if(!m->n)m->first_ms=s->ms;
        m->n++;m->last_us=s->started_us;m->missed=s->missed;m->errors+=s->error!=0;
        if(!s->error){me->valid_bits|=validity_bit[i];me->values.sampled[i]=s->ms;}
        else {me->valid_bits&=(uint8_t)~validity_bit[i];me->values.errors[i]++;}
        if(!s->error){
            if(i==0)me->values.surface_cC=s->first;
            else if(i==1){me->values.bmp_dC=s->first;me->values.pressure_Pa=s->second;}
            else {me->values.air_dC=s->first;me->values.humidity_dPct=s->second;}
        }
        if(me->previous_error[i]!=s->error||s->ms<4000U
#if DW_DIAGNOSTIC == 35
            || i==1
#endif
        ){
            SensorEvt *out=Q_NEW(SensorEvt,OUTPUT_SIG);QEvt header=out->super;
            *out=*s;out->super=header;QACTIVE_POST(AO_Output,&out->super,me);
        }
        me->previous_error[i]=s->error;
        return evaluate(me);
    }
    case LIVE_SIG:return evaluate(me);
    case STORE_DONE_SIG:return Q_HANDLED();
    default:return Q_SUPER(&QHsm_top);
    }
}
static QState healthy(Controller *me,QEvt const *e) { (void)me;(void)e;return Q_SUPER(&monitoring); }
static QState dry(Controller *me,QEvt const *e) { (void)me;(void)e;return Q_SUPER(&healthy); }
static QState approach(Controller *me,QEvt const *e) { (void)me;(void)e;return Q_SUPER(&healthy); }
static QState risk(Controller *me,QEvt const *e) { (void)me;(void)e;return Q_SUPER(&healthy); }
static QState degraded(Controller *me,QEvt const *e) { (void)me;(void)e;return Q_SUPER(&monitoring); }
void dw_controller_ctor(void) {
    QActive_ctor(&controller.super,Q_STATE_CAST(&initial));
    QTimeEvt_ctorX(&controller.tick,&controller.super,LIVE_SIG,0);
    memset(controller.previous_error,0xff,sizeof(controller.previous_error));
}
