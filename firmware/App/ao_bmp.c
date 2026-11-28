#include "dw_events.h"
#include "sensors.h"
typedef struct {
    QActive super; QTimeEvt period,wake;
    int32_t calibration[11],ut;
    uint32_t started,planned_ms,next_ms,missed;
    uint8_t stage,ready;
} Bmp;
static Bmp bmp;
QActive * const AO_Bmp=&bmp.super;
enum { ID,CAL,TEMP_CMD,TEMP_WAIT,TEMP_READ,PRESS_CMD,PRESS_WAIT,PRESS_READ };
static QState idle(Bmp *,QEvt const *);
static QState transfer(Bmp *,QEvt const *);
static QState converting(Bmp *,QEvt const *);
static QState fault(Bmp *, QEvt const *);
static QState sensor(Bmp *me,QEvt const *e) {
    if(e->sig==UART_LINE_SIG){
        CommandEvt const *c=(CommandEvt const *)e;
        dw_i2c_cancel();(void)QTimeEvt_disarm(&me->wake);me->ready=0;
        dw_i2c_fault(c->text[0]=='n');return Q_TRAN(&idle);
    }
    return Q_SUPER(&QHsm_top);
}
static void read_reg(Bmp *me,uint8_t reg,unsigned n) {
    dw_i2c_begin(reg,0,n,1);QTimeEvt_armX(&me->wake,250U*DW_TICK_HZ/1000U,0);
}
static void command(Bmp *me,uint8_t cmd) {
    dw_i2c_begin(0xf4,&cmd,1,0);QTimeEvt_armX(&me->wake,250U*DW_TICK_HZ/1000U,0);
}
static void result(Bmp *me,uint8_t error,int32_t t,int32_t p) {
    SensorEvt *e=Q_NEW(SensorEvt,BMP_VALUE_SIG);
    e->kind=1;e->first=t;e->second=p;e->error=error;
    e->started_us=me->started;e->completed_us=dw_now_us();e->ms=dw_now_ms();
    e->planned_ms=me->planned_ms;e->missed=me->missed;
    if(error)me->ready=0;
    QACTIVE_PUBLISH(&e->super,me);
}
static void release_sample(Bmp *me) {
    me->planned_ms=me->next_ms;
    me->next_ms+=1000U;
    me->started=dw_now_us();
}
static void start_sample(Bmp *me) {
    if (me->ready) {
        me->stage=TEMP_CMD;
        command(me,0x2e);
    } else {
        me->stage=ID;
        read_reg(me,0xd0,1);
    }
}
static QState initial(Bmp *me,QEvt const *e) {
    me->next_ms=dw_now_ms()+1U;
    (void)e;QTimeEvt_armX(&me->period,1,DW_TICK_HZ);return Q_TRAN(&idle);
}
static QState idle(Bmp *me,QEvt const *e) {
    switch(e->sig) {
    case BMP_WAKE_SIG:
        (void)QTimeEvt_wasDisarmed(&me->wake);return Q_HANDLED();
    case SAMPLE_SIG:
        release_sample(me);
        start_sample(me);
        return Q_TRAN(&transfer);
    default:return Q_SUPER(&sensor);
    }
}
static QState transfer(Bmp *me,QEvt const *e) {
    switch(e->sig) {
    case SAMPLE_SIG:me->missed++;me->next_ms+=1000U;return Q_HANDLED();
    case I2C_STEP_SIG:dw_i2c_service();return Q_HANDLED();
    case BMP_WAKE_SIG:
        if(!QTimeEvt_wasDisarmed(&me->wake) || QTimeEvt_getCtr(&me->wake)!=0U)return Q_HANDLED();
        dw_i2c_cancel();result(me,DW_TIMEOUT,0,0);return Q_TRAN(&fault);
    case I2C_DONE_SIG: {
        SensorEvt const *raw=(SensorEvt const *)e;
        (void)QTimeEvt_disarm(&me->wake);
        if (raw->error) {
            dw_i2c_cancel();
            result(me,raw->error,0,0);
            return Q_TRAN(&fault);
        }
        switch(me->stage) {
        case ID:
            if(raw->bytes[0]!=0x55){result(me,DW_ID,0,0);return Q_TRAN(&idle);}
            me->stage=CAL;read_reg(me,0xaa,22);break;
        case CAL:
            for(unsigned i=0;i<11;i++) {
                uint16_t v=(uint16_t)((raw->bytes[2*i]<<8)|raw->bytes[2*i+1]);
                if(!v||v==65535u){result(me,DW_RANGE,0,0);return Q_TRAN(&idle);}
                me->calibration[i]=(i>=3&&i<=5)?v:(int16_t)v;
            }
            me->ready=1;me->stage=TEMP_CMD;command(me,0x2e);break;
        case TEMP_CMD:case PRESS_CMD:
            me->stage=me->stage==TEMP_CMD?TEMP_WAIT:PRESS_WAIT;
            QTimeEvt_armX(&me->wake,(5U*DW_TICK_HZ+999U)/1000U,0);
            return Q_TRAN(&converting);
        case TEMP_READ:
            me->ut=(raw->bytes[0]<<8)|raw->bytes[1];
            me->stage=PRESS_CMD;command(me,0x34);break;
        case PRESS_READ: {
            int32_t t=0,p=0,up=(raw->bytes[0]<<8)|raw->bytes[1];
            uint8_t error=bmp_compensate(me->calibration,me->ut,up,&t,&p);
            result(me,error,t,p);return Q_TRAN(&idle);
        }
        default:result(me,DW_BUS_ERROR,0,0);return Q_TRAN(&idle);
        }
        return Q_HANDLED();
    }
    default:return Q_SUPER(&sensor);
    }
}
static QState converting(Bmp *me,QEvt const *e) {
    switch(e->sig) {
    case SAMPLE_SIG:me->missed++;me->next_ms+=1000U;return Q_HANDLED();
    case BMP_WAKE_SIG:
        if(!QTimeEvt_wasDisarmed(&me->wake) || QTimeEvt_getCtr(&me->wake)!=0U)return Q_HANDLED();
        if(me->stage==TEMP_WAIT){me->stage=TEMP_READ;read_reg(me,0xf6,2);}
        else {me->stage=PRESS_READ;read_reg(me,0xf6,3);}
        return Q_TRAN(&transfer);
    default:return Q_SUPER(&sensor);
    }
}
static QState fault(Bmp *me, QEvt const *e) {
    switch (e->sig) {
#if DW_DIAGNOSTIC == 35
    case Q_ENTRY_SIG:
        dw_write_marker(1);
        return Q_HANDLED();
    case Q_EXIT_SIG:
        dw_write_marker(0);
        return Q_HANDLED();
#endif
    case SAMPLE_SIG:
        release_sample(me);
        if (!dw_i2c_lines_ready()) {
            result(me,DW_BUS_ERROR,0,0);
            return Q_HANDLED();
        }
        start_sample(me);
        return Q_TRAN(&transfer);
    case BMP_WAKE_SIG:
        (void)QTimeEvt_wasDisarmed(&me->wake);
        return Q_HANDLED();
    case UART_LINE_SIG:
        dw_i2c_fault(((CommandEvt const *)e)->text[0]=='n');
        return Q_HANDLED();
    default:
        return Q_SUPER(&sensor);
    }
}
void dw_bmp_ctor(void) {
    QActive_ctor(&bmp.super,Q_STATE_CAST(&initial));
    QTimeEvt_ctorX(&bmp.period,&bmp.super,SAMPLE_SIG,0);
    QTimeEvt_ctorX(&bmp.wake,&bmp.super,BMP_WAKE_SIG,0);
}
