#include "dw_events.h"
#include "journal.h"
#include <string.h>
typedef struct {
    QActive super;QTimeEvt io_timer;
    QEQueue deferred;QEvtPtr deferred_slots[4];
    char pending[448];unsigned length;
    SnapshotEvt latest;
    dw_journal disk;
    dw_sd_async sd;dw_sd_action action;
    dw_episode jobs[4],export_copy[32];
    uint32_t job_time[4],job_generation[4],id_cursor,current_generation,current_id;
    uint32_t ticket,submitted_us,sd_errors,lost,tx_errors,export_at,report_sequence;
    uint8_t jobs_in,jobs_out,jobs_n,io_mode,online,export_n,export_i,exporting,report_row;
#if DW_DIAGNOSTIC == 28
    uint8_t rx_diag_printed;
#endif
} Output;
static Output output;
QActive * const AO_Output=&output.super;
enum { IO_IDLE,IO_INIT,IO_DELAY,IO_SPI };
static QState active(Output *,QEvt const *);
static QState ready(Output *,QEvt const *);
static QState sending(Output *,QEvt const *);
static void advance_io(Output *,uint8_t const *,unsigned);
static void next_storage(Output *);
static void text(Output *me,char const *s) {
    while(*s&&me->length<sizeof(me->pending)-2)me->pending[me->length++]=*s++;
    if(*s)me->tx_errors++;
}
static void number(Output *me,uint32_t value) {
    char b[10];unsigned n=0;do{b[n++]=(char)('0'+value%10U);value/=10U;}while(value);
    while(n&&me->length<sizeof(me->pending)-2)me->pending[me->length++]=b[--n];
}
static void kv(Output *me,char const *key,uint32_t value) { text(me," ");text(me,key);text(me,"=");number(me,value); }
static void signed_kv(Output *me,char const *key,int32_t v) {
    text(me," ");text(me,key);text(me,"=");if(v<0)text(me,"-");number(me,v<0?0U-(uint32_t)v:(uint32_t)v);
}
static void live(Output *me,char const *name) {
    SnapshotEvt const *v=&me->latest;uint32_t now=dw_now_ms();
    text(me,name);kv(me,"ms",now);kv(me,"state",v->condition);kv(me,"valid",v->valid);
    signed_kv(me,"surface",v->surface_cC);signed_kv(me,"dew",v->dew_cC);signed_kv(me,"margin",v->margin_cC);
    signed_kv(me,"w",v->mixing_cg_kg);signed_kv(me,"pressure",v->pressure_Pa);
    kv(me,"ntc_age",now-v->sampled[0]);kv(me,"bmp_age",now-v->sampled[1]);kv(me,"dht_age",now-v->sampled[2]);
    kv(me,"errors",v->errors[0]+v->errors[1]+v->errors[2]);kv(me,"sd_err",me->sd_errors);kv(me,"lost",me->lost);
    uint32_t counts[3];dw_uart_counts(counts);
    kv(me,"ore",counts[0]);kv(me,"drop",counts[1]);kv(me,"pool_drop",counts[2]);
}
static void notify(Output *me,int ready,int ok,unsigned error) {
    StoreReplyEvt *e=Q_NEW(StoreReplyEvt,STORE_LOG_SIG);
    e->ready=(uint8_t)ready;e->ok=(uint8_t)ok;e->error=(uint8_t)error;
    e->id=ready?me->disk.latest_id:me->disk.pending.episode.id;
    e->ms=dw_now_ms();e->us=dw_now_us()-me->submitted_us;
    e->sequence=me->disk.pending.sequence;e->sector=DW_JOURNAL_FIRST+me->disk.target;
    e->flags=(uint8_t)me->disk.pending.episode.flags;
    if(ready){
        StoreReplyEvt *reply=Q_NEW(StoreReplyEvt,STORE_DONE_SIG);QEvt header=reply->super;
        *reply=*e;reply->super=header;QACTIVE_POST(AO_Controller,&reply->super,me);
    }
    if(!QACTIVE_POST_X(&me->super,&e->super,0,me))me->lost++;
}
static void card_failed(Output *me,unsigned error) {
    dw_spi_cancel();dw_write_marker(0);me->ticket++;me->online=0;me->sd_errors++;
    (void)QTimeEvt_disarm(&me->io_timer);me->io_mode=IO_INIT;
    notify(me,1,0,error);QTimeEvt_armX(&me->io_timer,DW_TICK_HZ,0);
}
static void transfer(Output *me) {
    me->io_mode=IO_SPI;
    if(!dw_spi_begin(&me->action,++me->ticket)){card_failed(me,100);return;}
    QTimeEvt_armX(&me->io_timer,30U*DW_TICK_HZ/1000U,0);
}
static void next_storage(Output *me) {
    uint32_t sector;int write;
    if(me->io_mode!=IO_IDLE||!me->online)return;
    if(me->disk.complete&&!me->disk.phase&&me->jobs_n){
        dw_episode e=me->jobs[me->jobs_out];
        uint32_t generation=me->job_generation[me->jobs_out];
        if(!e.id){
            if(!me->current_id||me->current_generation!=generation){
                me->current_generation=generation;me->current_id=++me->id_cursor;
                if(!me->current_id)me->current_id=++me->id_cursor;
            }
            e.id=me->current_id;
        }
        me->submitted_us=me->job_time[me->jobs_out];
        me->jobs_out=(me->jobs_out+1U)&3U;me->jobs_n--;
        if(!dw_journal_submit(&me->disk,&e)){me->lost++;return;}
    }
    if(!dw_journal_plan(&me->disk,&sector,&write))return;
    if(write&&!(me->disk.pending.episode.flags&DW_OPEN))dw_write_marker(1);
    dw_sd_begin(&me->sd,write?DW_SD_WRITE:DW_SD_READ,sector,me->disk.bytes,dw_now_ms());
    advance_io(me,0,0);
}
static void advance_io(Output *me,uint8_t const *rx,unsigned n) {
    if(dw_sd_advance(&me->sd,dw_now_ms(),rx,n,&me->action)){
        if(me->action.delay_ms){
            me->io_mode=IO_DELAY;
            QTimeEvt_armX(&me->io_timer,(me->action.delay_ms*DW_TICK_HZ+999U)/1000U,0);
        }else transfer(me);
        return;
    }
    me->io_mode=IO_IDLE;
    if(!me->sd.success){card_failed(me,me->sd.error);return;}
    if(me->sd.operation==DW_SD_WRITE)dw_write_marker(0);
    if(me->sd.operation==DW_SD_INIT){
        memset(&me->disk,0,sizeof(me->disk));me->online=1;next_storage(me);return;
    }
    int was_complete=me->disk.complete;
    int result=dw_journal_complete_io(&me->disk,1);
    if(!was_complete&&me->disk.complete){
        if((int32_t)(me->disk.latest_id-me->id_cursor)>0)me->id_cursor=me->disk.latest_id;
        notify(me,1,1,0);
        dw_episode open=me->disk.open.episode;
        if(open.id){
            unsigned i=(open.id-1U)%32U;
            if(me->disk.closed[i].episode.id!=open.id&&(int32_t)(open.id-me->disk.closed[i].episode.id)>0){
                open.flags=(open.flags&~DW_OPEN)|DW_INTERRUPTED;
                me->jobs[me->jobs_in]=open;me->job_time[me->jobs_in]=dw_now_us();me->job_generation[me->jobs_in]=0;
                me->jobs_in=(me->jobs_in+1U)&3U;me->jobs_n++;
            }
        }
    }
    if(result==DW_STORE_COMMIT||result==DW_STORE_ERROR){
        dw_write_marker(0);notify(me,0,result==DW_STORE_COMMIT,0);
    }
    next_storage(me);
}
static void format(Output *me,QEvt const *e) {
    me->length=0;
    if(e->sig==SENSOR_STATS_SIG){
        SensorStatsEvt const *r=(SensorStatsEvt const *)e;SensorStats const *m=&r->values;
        static char const *names[]={"ntc","bmp","dht"};
        text(me,"STAT ");text(me,names[r->kind]);kv(me,"n",m->n);
        kv(me,"min",m->duration_min);kv(me,"avg",m->n?(uint32_t)(m->duration_sum/m->n):0);kv(me,"max",m->duration_max);
        text(me,"\nPERIOD ");text(me,names[r->kind]);kv(me,"n",m->n?m->n-1U:0);
        kv(me,"min_us",m->gap_min);kv(me,"avg_us",m->n>1?(uint32_t)(m->gap_sum/(m->n-1U)):0);kv(me,"max_us",m->gap_max);
        kv(me,"late_ms",m->late_ms);kv(me,"missed",m->missed);kv(me,"first_ms",m->first_ms);kv(me,"errors",m->errors);
    }else if(e->sig==STATUS_VALUE_SIG){
        StatusEvt const *r=(StatusEvt const *)e;me->latest=r->values;
        live(me,"STATUS");kv(me,"lf_us",r->lf_us);kv(me,"reply_us",dw_now_us()-r->lf_us);
    }else if(e->sig==SNAPSHOT_SIG||e->sig==STATE_SIG){
        me->latest=*(SnapshotEvt const *)e;
        live(me,e->sig==STATE_SIG?"STATE":"LIVE");
        if(e->sig==SNAPSHOT_SIG){
            kv(me,"n",++me->report_sequence);
            /* The two wire records describe one snapshot. Use one queue
             * entry and one TX submission for the pair. */
            text(me,"\n");
            char *clock=me->pending+me->length;
            dw_bsp_clock(clock,sizeof(me->pending)-me->length-2);
            me->length+=strlen(clock);
            kv(me,"tx_err",me->tx_errors);
        }
    }else if(e->sig==OUTPUT_SIG){
        SensorEvt const *s=(SensorEvt const *)e;
        static char const * const name[]={"NTC","BMP","DHT"};
        text(me,"SENSOR ");text(me,s->kind<3?name[s->kind]:"unknown");
        kv(me,"ms",s->ms);kv(me,"error",s->error);kv(me,"duration_us",s->completed_us-s->started_us);
    }else if(e->sig==STORE_LOG_SIG){
        StoreReplyEvt const *r=(StoreReplyEvt const *)e;
        text(me,r->ready?"CARD":"SD");kv(me,"ms",r->ms);kv(me,"ok",r->ok);kv(me,"id",r->id);
        kv(me,"flags",r->flags);kv(me,"sequence",r->sequence);kv(me,"sector",r->sector);kv(me,"us",r->us);kv(me,"error",r->error);
    }else if(e->sig==UART_LINE_SIG){
        CommandEvt const *c=(CommandEvt const *)e;
        if(!strcmp(c->text,"status")){
            CommandEvt *q=Q_NEW(CommandEvt,CONTROLLER_QUERY_SIG);q->lf_us=c->lf_us;q->text[0]=0;
            QACTIVE_POST(AO_Controller,&q->super,me);return;
        }
        else if(!strcmp(c->text,"nack")||!strcmp(c->text,"recover")){
            CommandEvt *q=Q_NEW(CommandEvt,UART_LINE_SIG);
            memcpy(q->text,c->text,sizeof(q->text));QACTIVE_POST(AO_Bmp,&q->super,me);
            text(me,"ACK ");text(me,c->text);
        }
        else if(!strcmp(c->text,"limits"))text(me,"LIMITS approach=200 dry=300 risk=0 clear=100 hold_ms=5000");
        else if(!strcmp(c->text,"identity"))text(me,"BUILD id=" DW_BUILD_ID);
        else if(!strcmp(c->text,"stats")||!strcmp(c->text,"STATS")){
            CommandEvt *q=Q_NEW(CommandEvt,CONTROLLER_QUERY_SIG);q->text[0]='S';
            QACTIVE_POST(AO_Controller,&q->super,me);text(me,"ACK stats");
        }
        else if(!strcmp(c->text,"export")||!strcmp(c->text,"episodes")){
            if(me->exporting)text(me,"ERR export_busy");
            else if(!me->disk.complete||!me->online)text(me,"ERR journal_unavailable");
            else {
                me->export_n=(uint8_t)dw_journal_export(&me->disk,me->export_copy);
                me->export_i=0;me->exporting=1;me->export_at=dw_now_us();
                text(me,"EPISODES");kv(me,"count",me->export_n);
            }
        }else if(!strcmp(c->text,"TASKS")||!strcmp(c->text,"tasks")||!strcmp(c->text,"STACK")||
                 !strcmp(c->text,"QSTAT")||!strcmp(c->text,"mem")||!strcmp(c->text,"MEM")){
            if(me->report_row)text(me,"ERR metrics_busy");
            else {text(me,c->text[0]=='m'||c->text[0]=='M'?"ACK mem":"ACK tasks");me->report_row=1;}
        }else if(!strcmp(c->text,"ERR line-too-long"))text(me,"ERR line_overflow");
        else {
            text(me,"ERR unknown");
#if defined(DW_DIAGNOSTIC) && (DW_DIAGNOSTIC == 25 || DW_DIAGNOSTIC == 28)
            /* Inspect the line that actually reached the AO when the wire
             * capture and command dispatch disagree. */
            static char const digits[]="0123456789abcdef";
            text(me," rx_hex=");
            for(unsigned i=0;i<sizeof(c->text)&&c->text[i];i++){
                uint8_t byte=(uint8_t)c->text[i];
                me->pending[me->length++]=digits[byte>>4];
                me->pending[me->length++]=digits[byte&15U];
            }
#endif
        }
        kv(me,"lf_us",c->lf_us);kv(me,"reply_us",dw_now_us()-c->lf_us);
#if DW_DIAGNOSTIC == 28
        if (!me->rx_diag_printed) {
            extern void dw_bsp_rx_diag(char *, unsigned);
            text(me, "\n");
            dw_bsp_rx_diag(me->pending + me->length, sizeof(me->pending) - me->length - 1U);
            me->length += strlen(me->pending + me->length);
            me->rx_diag_printed = 1;
        }
#endif
    }
    me->pending[me->length++]='\n';
}
static int export_line(Output *me) {
    if(me->report_row){
        unsigned row=me->report_row-1U;
        dw_bsp_report(me->pending,sizeof(me->pending)-2,row);
        if(++me->report_row==9)me->report_row=0;
        me->length=strlen(me->pending);
        if(row==6){
            kv(me,"journal",sizeof(me->disk));kv(me,"export",sizeof(me->export_copy));
            kv(me,"defer_min",QEQueue_getMin(&me->deferred));
            kv(me,"defer_capacity",Q_DIM(me->deferred_slots)+1U);
        }
        me->pending[me->length++]='\n';
        return dw_uart_write(me->pending,me->length);
    }
    if(!me->exporting)return 1;
    me->length=0;
    if(me->export_i==me->export_n){
        text(me,"END");kv(me,"count",me->export_n);kv(me,"export_us",dw_now_us()-me->export_at);me->exporting=0;
    }else{
        dw_episode const *e=&me->export_copy[me->export_i++];
        text(me,"EP");kv(me,"id",e->id);kv(me,"start",e->start_ms);kv(me,"duration",e->duration_ms);
        kv(me,"peak",e->peak_cC);kv(me,"flags",e->flags);
    }
    me->pending[me->length++]='\n';
    return dw_uart_write(me->pending,me->length);
}
static QState initial(Output *me,QEvt const *e) {
    (void)e;QEQueue_init(&me->deferred,me->deferred_slots,Q_DIM(me->deferred_slots));
    me->io_mode=IO_INIT;
#if DW_DIAGNOSTIC != 35
    /* Let the initial sensor transactions run before scanning the SD journal. */
    const unsigned first_scan_ticks = 1500U * DW_TICK_HZ / 1000U;
    QTimeEvt_armX(&me->io_timer, first_scan_ticks, 0);
#endif
    return Q_TRAN(&ready);
}
static QState active(Output *me,QEvt const *e) {
    switch(e->sig){
    case SD_WAKE_SIG:
        if(!QTimeEvt_wasDisarmed(&me->io_timer) || QTimeEvt_getCtr(&me->io_timer)!=0U)return Q_HANDLED();
        if(me->io_mode==IO_INIT){dw_sd_begin(&me->sd,DW_SD_INIT,0,0,dw_now_ms());advance_io(me,0,0);}
        else if(me->io_mode==IO_DELAY)transfer(me);
        else if(me->io_mode==IO_SPI)card_failed(me,101);
        return Q_HANDLED();
    case SPI_DONE_SIG:{
        SensorEvt const *s=(SensorEvt const *)e;
        if(me->io_mode!=IO_SPI||s->started_us!=me->ticket)return Q_HANDLED();
        (void)QTimeEvt_disarm(&me->io_timer);
        if(s->error)card_failed(me,102);else advance_io(me,s->bytes,s->raw);
        return Q_HANDLED();
    }
    case STORE_SIG:{
        StoreEvt const *s=(StoreEvt const *)e;
        if(me->jobs_n==4){me->lost++;return Q_HANDLED();}
        me->jobs[me->jobs_in]=s->episode;me->job_time[me->jobs_in]=s->requested_us;
        me->job_generation[me->jobs_in]=s->generation;
        me->jobs_in=(me->jobs_in+1U)&3U;me->jobs_n++;next_storage(me);return Q_HANDLED();
    }
    default:return Q_SUPER(&QHsm_top);
    }
}
static QState ready(Output *me,QEvt const *e) {
    switch(e->sig){
    case OUTPUT_SIG:case UART_LINE_SIG:case SNAPSHOT_SIG:case STATE_SIG:case STORE_LOG_SIG:case STATUS_VALUE_SIG:case SENSOR_STATS_SIG:
        format(me,e);
        if(me->length&&!dw_uart_write(me->pending,me->length))return Q_TRAN(&sending);
        return Q_HANDLED();
    case UART_EMPTY_SIG:
        if(QActive_recall(&me->super,&me->deferred))return Q_HANDLED();
        if(!export_line(me))return Q_TRAN(&sending);
        return Q_HANDLED();
    default:return Q_SUPER(&active);
    }
}
static QState sending(Output *me,QEvt const *e) {
    switch(e->sig){
    case UART_EMPTY_SIG:
        if(dw_uart_write(me->pending,me->length))return Q_TRAN(&ready);
        return Q_HANDLED();
    case OUTPUT_SIG:case UART_LINE_SIG:case SNAPSHOT_SIG:case STATE_SIG:case STORE_LOG_SIG:case STATUS_VALUE_SIG:case SENSOR_STATS_SIG:
        if(!QActive_defer(&me->super,&me->deferred,e))me->lost++;
        return Q_HANDLED();
    default:return Q_SUPER(&active);
    }
}
void dw_output_ctor(void) {
    QActive_ctor(&output.super,Q_STATE_CAST(&initial));
    QTimeEvt_ctorX(&output.io_timer,&output.super,SD_WAKE_SIG,0);
}
