/* Production five-AO HSMs/QP ownership; fake ADC, GPIO-I2C and SPI boundaries.
 * SPI still executes the actual SD command/sector/journal state machines.
 * Synthetic ticks are deterministic host time, not a simulator timing claim. */
#include "dw_events.h"
#include "sensors.h"
#include "journal.h"
#include "fixtures/fake_sd_bytebus.h"
#include <stdio.h>
#include <stdlib.h>
extern void dw_ntc_ctor(void),dw_controller_ctor(void),dw_output_ctor(void),dw_bmp_ctor(void),dw_dht_ctor(void);
static uint32_t now,now_ms;
static unsigned adc_pending,adc_requests,adc_raw=2048,uart_block,spi_pending,i2c_pending,dht_pending,hold_spi;
static unsigned reg_address,read_length,bmp_command,led_on,bmp_fault;
static unsigned i2c_stuck,i2c_starts;
static uint8_t dht_error;
static uint32_t spi_ticket;
static dw_sd_action spi_action;
static card media;
static char last_live[256],last_state[256],last_status[256],last_ep[256],last_end[256];
static unsigned committed,ended,live_lines,store_faults,card_ready;
static unsigned metric_lines,clock_lines,host_report_rows[8];
static unsigned deferred_report_rows;
static unsigned limits_replies;
static QEvtPtr queues[5][16];
static QSubscrList subscribers[MAX_PUB_SIG];
static QF_MPOOL_EL(CommandEvt) pool[64];
uint32_t dw_now_us(void){return now;}
uint32_t dw_now_ms(void){return now_ms;}
void dw_adc_begin(void){assert(!adc_pending);adc_pending=1;adc_requests++;}
void dw_adc_cancel(void){adc_pending=0;}
void dw_dht_low(void){}
void dw_dht_release(void){dht_pending=1;}
void dw_dht_cancel(void){dht_pending=0;}
void dw_i2c_begin(uint8_t reg,uint8_t const *p,unsigned n,int read){
    assert(!i2c_pending);i2c_pending=1;reg_address=reg;read_length=read?n:0;
    ++i2c_starts;
    if(!read){assert(reg==0xf4&&n==1);bmp_command=p[0];}
}
void dw_i2c_cancel(void){i2c_pending=0;}
int dw_i2c_lines_ready(void){return !i2c_stuck;}
void dw_i2c_fault(unsigned on){bmp_fault=on;}
void dw_i2c_service(void){}
void dw_led(unsigned on){led_on=on;}
void dw_eval_marker(unsigned on){(void)on;}
void dw_adc_marker(unsigned on){(void)on;}
void dw_write_marker(unsigned on){(void)on;}
void dw_driver_counts(uint32_t v[4]){v[0]=v[1]=v[2]=v[3]=0;}
void dw_uart_counts(uint32_t v[3]){v[0]=v[1]=v[2]=0;}
int dw_spi_begin(dw_sd_action const *a,uint32_t ticket){
    assert(!spi_pending);spi_action=*a;spi_ticket=ticket;spi_pending=1;return 1;
}
void dw_spi_cancel(void){spi_pending=0;}
int dw_uart_write(char const *s,unsigned n){
    if(uart_block)return 0;
    char line[448];assert(n<sizeof(line));memcpy(line,s,n);line[n]=0;
    if(!strncmp(line,"LIVE ",5)){
        size_t length=strcspn(line,"\n");assert(length<sizeof(last_live));
        memcpy(last_live,line,length);last_live[length]=0;live_lines++;
    }
    if(!strncmp(line,"STATE ",6))strcpy(last_state,line);
    if(!strncmp(line,"STATUS ",7))strcpy(last_status,line);
    if(!strncmp(line,"EP ",3))strcpy(last_ep,line);
    if(!strncmp(line,"END ",4))strcpy(last_end,line);
    if(!strncmp(line,"STAT ",5)&&strstr(line,"\nPERIOD "))metric_lines++;
    if(!strncmp(line,"CLOCK ",6)||strstr(line,"\nCLOCK "))clock_lines++;
    if(!strncmp(line,"SD ",3)&&strstr(line," ok=1 "))committed++;
    if(!strncmp(line,"END ",4))ended++;
    if(!strncmp(line,"CARD ",5)&&strstr(line," ok=0 "))store_faults++;
    if(!strncmp(line,"CARD ",5)&&strstr(line," ok=1 "))card_ready++;
    if(!strncmp(line,"HOST QSTAT row=6",16) &&
       strstr(line," defer_min=4 defer_capacity=5"))
        deferred_report_rows++;
    if(!strncmp(line,"LIMITS approach=200 dry=300 risk=0 clear=100 hold_ms=5000 lf_us=",
                strlen("LIMITS approach=200 dry=300 risk=0 clear=100 hold_ms=5000 lf_us=")))
        limits_replies++;
    return 1;
}
void dw_bsp_report(char *s,unsigned n,unsigned row){assert(row<8);host_report_rows[row]++;snprintf(s,n,"HOST QSTAT row=%u",row);}
void dw_bsp_clock(char *s,unsigned n){snprintf(s,n,"CLOCK ms=%u us=%u",now_ms,now);}
void QF_onStartup(void){}
void QF_onCleanup(void){}
void QF_onClockTick(void){}
Q_NORETURN Q_onError(char const *module,int_t id){fprintf(stderr,"QP assertion %s:%d\n",module,id);abort();}
static int completion(int complete_adc){
    SensorEvt *e;
    if(adc_pending&&complete_adc){
        adc_pending=0;e=Q_NEW(SensorEvt,ADC_DONE_SIG);e->raw=(uint16_t)adc_raw;
        QACTIVE_POST(AO_Ntc,&e->super,0);return 1;
    }
    if(dht_pending){
        static uint8_t const frame[]={2,88,0,240,74};
        dht_pending=0;e=Q_NEW(SensorEvt,DHT_DONE_SIG);e->error=dht_error;memcpy(e->bytes,frame,5);
        QACTIVE_POST(AO_Dht,&e->super,0);return 1;
    }
    if(i2c_pending){
        i2c_pending=0;e=Q_NEW(SensorEvt,I2C_DONE_SIG);
        e->error=i2c_stuck ? DW_BUS_ERROR : (bmp_fault ? DW_NACK : DW_OK);
        memset(e->bytes,0,24);
        if(reg_address==0xd0)e->bytes[0]=0x55;
        else if(reg_address==0xaa){
            int32_t const c[]={408,-72,-14383,32741,32757,23153,6190,4,-32768,-8711,2868};
            for(unsigned i=0;i<11;i++){e->bytes[2*i]=(uint8_t)((uint32_t)c[i]>>8);e->bytes[2*i+1]=(uint8_t)c[i];}
        }else if(reg_address==0xf6){
            unsigned raw=bmp_command==0x2e?27898:23843;
            e->bytes[0]=(uint8_t)(raw>>8);e->bytes[1]=(uint8_t)raw;
            assert(read_length==2||read_length==3);
        }
        QACTIVE_POST(AO_Bmp,&e->super,0);return 1;
    }
    if(spi_pending&&!hold_spi){
        spi_pending=0;e=Q_NEW(SensorEvt,SPI_DONE_SIG);e->started_us=spi_ticket;e->raw=spi_action.length;e->error=0;
        if(spi_action.cs>=0)cs(&media,spi_action.cs);
        for(unsigned i=0;i<spi_action.length;i++)e->bytes[i]=byte(&media,spi_action.tx[i]);
        QACTIVE_POST(AO_Output,&e->super,0);return 1;
    }
    return 0;
}
static void drain(int complete_adc){
    for(unsigned budget=0;budget<20000;budget++){
        QActive *ordered[]={AO_Dht,AO_Ntc,AO_Controller,AO_Bmp,AO_Output};
        int progress=0;
        for(unsigned i=0;i<5;i++){
            if(QEQueue_isEmpty(&ordered[i]->eQueue))continue;
            QEvt const *e=QActive_get_(ordered[i]);QASM_DISPATCH(ordered[i],e,ordered[i]->prio);QF_gc(e);
            progress=1;break;
        }
        if(!progress&&!completion(complete_adc))return;
    }
    assert(!"event processing did not quiesce");
}
static void ticks(unsigned n,int complete_adc){
    for(unsigned i=0;i<n;i++){now+=1000;now_ms++;QTIMEEVT_TICK_X(0,0);drain(complete_adc);}
}
static void hold_first_spi(void) {
    hold_spi=1;
    for(unsigned ms=0;ms<2000 && !spi_pending;ms++) ticks(1,1);
    assert(spi_pending && !card_ready);
}
static void command(char const *text){
    CommandEvt *e=Q_NEW(CommandEvt,UART_LINE_SIG);strcpy(e->text,text);e->lf_us=now;
    QACTIVE_POST(AO_Output,&e->super,0);drain(1);
}
static void inject_spi_completion(uint32_t ticket) {
    SensorEvt *late=Q_NEW(SensorEvt,SPI_DONE_SIG);
    late->started_us=ticket;
    late->raw=24;
    late->error=0;
    memset(late->bytes,0,sizeof(late->bytes));
    QACTIVE_POST(AO_Output,&late->super,0);
    drain(1);
}
int main(int argc,char **argv){
    int wrap=argc==2&&!strcmp(argv[1],"--clock-wrap");
    if(wrap)now=UINT32_MAX-4000000U;
    memset(media.media,255,sizeof(media.media));
    QF_init();QF_poolInit(pool,sizeof(pool),sizeof(CommandEvt));QActive_psInit(subscribers,Q_DIM(subscribers));
    dw_output_ctor();dw_controller_ctor();dw_ntc_ctor();dw_bmp_ctor();dw_dht_ctor();
    QActive *actors[]={AO_Output,AO_Controller,AO_Ntc,AO_Bmp,AO_Dht};
    unsigned const priorities[]={1,3,4,2,5};
    for(unsigned i=0;i<5;i++)QActive_start(actors[i],QF_prioSpec(priorities[i],0),queues[i],16,0,0,0);
    if(argc==2&&!strcmp(argv[1],"--limits-during-sd")){
        command("limits");assert(limits_replies==1&&!spi_pending&&!card_ready);
        hold_first_spi();
        uint32_t ticket=spi_ticket;
        command("limits");assert(limits_replies==2&&spi_pending&&spi_ticket==ticket&&!card_ready);
        hold_spi=0;drain(1);ticks(5,1);
        assert(card_ready==1&&!store_faults);
        command("limits");assert(limits_replies==3&&QF_getPoolUse(1)==0);
        puts("QP limits PASS: exact reply before, during pending SPI, and after journal scan");
        return 0;
    }
    if(argc==2&&!strcmp(argv[1],"--late-done")){
        hold_first_spi();uint32_t old=spi_ticket;
        ticks(30,1);assert(!spi_pending&&store_faults==1);
        inject_spi_completion(old);
        assert(!spi_pending&&spi_ticket==old&&store_faults==1&&card_ready==0);
        ticks(1000,1);assert(spi_pending&&spi_ticket!=old);
        uint32_t current=spi_ticket;
        for(unsigned i=0;i<2;i++){
            inject_spi_completion(old);
            assert(spi_pending&&spi_ticket==current&&store_faults==1);
        }
        hold_spi=0;drain(1);ticks(10,1);
        assert(card_ready==1&&store_faults==1&&QF_getPoolUse(1)==0);
        puts("QP late DONE PASS: 30 ms timeout, old ticket ignored during idle backoff and twice during the next request; successful recovery");return 0;
    }
    if(argc==2&&!strcmp(argv[1],"--stale-timer")){
        hold_first_spi();ticks(29,1);assert(spi_pending&&!store_faults);
        now+=1000;now_ms++;QTIMEEVT_TICK_X(0,0); /* watchdog is now queued */
        QEvt const *stale=AO_Output->eQueue.frontEvt.e;assert(stale&&stale->sig==SD_WAKE_SIG);
        QACTIVE_POST(AO_Output,stale,0); /* another older expiry already queued */
        SensorEvt *e=Q_NEW(SensorEvt,SPI_DONE_SIG);
        e->started_us=spi_ticket;e->raw=spi_action.length;e->error=0;
        if(spi_action.cs>=0)cs(&media,spi_action.cs);
        for(unsigned i=0;i<spi_action.length;i++)e->bytes[i]=byte(&media,spi_action.tx[i]);
        spi_pending=0;hold_spi=0;
        QACTIVE_POST_LIFO(AO_Output,&e->super); /* completion dispatches first */
        drain(1);ticks(5,1);
        assert(!store_faults&&card_ready==1&&QF_getPoolUse(1)==0);
        puts("QP stale watchdog PASS: earlier completion starts next SPI operation; queued old timeout does not cancel it");
        return 0;
    }
    ticks(7251,1);
    assert(adc_requests==240&&live_lines==7&&!store_faults);
    assert(strstr(last_live,"valid=7 ")&&strstr(last_live,"surface=2499 "));
    command("status");assert(strstr(last_status,"ntc_age=0 ")&&strstr(last_status,"ms=7251 "));
    command("stats");assert(metric_lines==3&&clock_lines==7);
    command("TASKS");QEvt const uart_empty=QEVT_INITIALIZER(UART_EMPTY_SIG);
    for(unsigned i=0;i<8;i++){QACTIVE_POST(AO_Output,&uart_empty,0);drain(1);}
    for(unsigned i=0;i<8;i++)assert(host_report_rows[i]==1);
    command("STACK");
    for(unsigned i=0;i<8;i++){QACTIVE_POST(AO_Output,&uart_empty,0);drain(1);}
    for(unsigned i=0;i<8;i++)assert(host_report_rows[i]==2);
    uart_block=1;
    command("limits");
    command("limits");
    uart_block=0;
    for(unsigned i=0;i<2;i++){QACTIVE_POST(AO_Output,&uart_empty,0);drain(1);}
    command("QSTAT");
    for(unsigned i=0;i<8;i++){QACTIVE_POST(AO_Output,&uart_empty,0);drain(1);}
    for(unsigned i=0;i<8;i++)assert(host_report_rows[i]==3);
    assert(deferred_report_rows==1);
    puts("STACK/QSTAT PASS: all report rows, deferred low-water 4 of 5 after one deferred command");
    ticks(250,0);assert(adc_pending);ticks(20,0);assert(!adc_pending);
    assert(strstr(last_state,"state=0 valid=5 "));
    ticks(230,1);assert(strstr(last_state,"state=1 valid=7 "));
    /* Risk opens and checkpoints, then clears only after five safe seconds. */
    adc_raw=2900;ticks(1000,1);assert(led_on&&strstr(last_state,"state=3 valid=7 "));
    adc_raw=2048;ticks(5500,1);assert(strstr(last_state,"state=1 valid=7 "));
    ticks(100,1);assert(committed>=3);
    unsigned records=0;dw_record r;
    for(unsigned i=0;i<64;i++)if(dw_record_read(media.media[i],&r)&&!(r.episode.flags&DW_OPEN)){records++;assert(r.episode.id==1);assert(r.episode.duration_ms>=5000);}
    assert(records==1);
    command("export");QEvt const empty=QEVT_INITIALIZER(UART_EMPTY_SIG);
    for(unsigned i=0;i<4;i++){QACTIVE_POST(AO_Output,&empty,0);drain(1);}assert(ended==1);
    assert(strstr(last_ep," start=")&&strstr(last_ep," duration=")&&strstr(last_ep," peak="));
    assert(strstr(last_end," export_us="));
    dht_error=DW_CHECKSUM;
    ticks(2500,1);
    assert(strstr(last_state,"state=0 valid=6 "));
    dht_error=0;
    ticks(2500,1);
    assert(strstr(last_state,"state=1 valid=7 "));
    i2c_stuck=1;
    ticks(1100,1);
    assert(strstr(last_state,"state=0 valid=3 "));
    unsigned fault_starts=i2c_starts;
    ticks(2000,1);
    assert(i2c_starts==fault_starts && strstr(last_state,"state=0 valid=3 "));
    i2c_stuck=0;
    ticks(2100,1);
    assert(i2c_starts>fault_starts && strstr(last_state,"state=1 valid=7 "));
    command("nack");ticks(1100,1);assert(bmp_fault&&strstr(last_state,"state=0 valid=3 "));
    command("recover");ticks(1100,1);assert(!bmp_fault&&strstr(last_state,"state=1 valid=7 "));
    uart_block=1;ticks(1000,1);uart_block=0;
    QACTIVE_POST(AO_Output,&empty,0);drain(1);
    assert(QF_getPoolUse(1)==0);
    if(wrap){assert(now_ms>15000U&&now<now_ms*1000U);puts("Independent ms/us clock wrap PASS: freshness, risk duration and SD after 32-bit us wrap");}
    printf("QP five-AO chain PASS: ADC30/240IRQ-equivalent host completions; three sensors; timeout/recovery; risk hysteresis; %u SD commits; CRC export; UART retry; poolMin=%u\n",committed,(unsigned)QF_getPoolMin(1));
    return 0;
}
