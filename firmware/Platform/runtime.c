#include "runtime.h"
#include "board.h"
#include "sampling.h"
#include "dew.h"
#include "journal.h"
#include <string.h>
#include "FreeRTOS.h"
#include "task.h"
#include "queue.h"
#include "semphr.h"
#include "os_clock.h"

extern UART_HandleTypeDef huart2;
extern uint8_t _estack;
extern uint32_t _Min_Stack_Size;
#ifndef DW_BUILD_ID
#define DW_BUILD_ID "lab3-local"
#endif

enum { NTC, BMP, DHT, EVAL, CLI, STORE, REPORT, LOOP, TASKS };
static const char *const names[TASKS] = {"ntc","bmp","dht","eval","cli","sd","report","loop"};
static const uint16_t periods[] = {250,1000,2500};
static const uint16_t ages[] = {1000,3000,6000};
typedef struct {
    uint64_t sum;
    uint32_t n, lo, hi;
} spread;
typedef struct {
    spread duration, gap, lateness;
    uint32_t due, prev_us, last_ms, first_ms, errors, missed;
    dw_error error;
    uint8_t valid;
} channel;
static channel sensor[3];
static spread spent[TASKS], eval_latency, reply_latency, commit_latency, export_duration;
static uint32_t boot_us, last_loop, next_report, report_seq;
static uint32_t *paint_low, *paint_high;
static uint32_t stack_peak;
static volatile uint32_t rx_overrun, rx_dropped;
static volatile uint16_t rx_in, rx_out;
static uint8_t rx_bytes[128];
static uint32_t rx_lf[128];
static char command[64], output[384];
static unsigned command_len, out_len;
static int command_discard, export_running;
static uint32_t seen_loss, tx_fail, export_at, checkpoint_at;
static dw_episode export_copy[DW_JOURNAL_COUNT], ending[4];
static unsigned export_n, export_i, ending_in, ending_out, ending_n, lost_episodes;
static dw_risk risk;
static dw_journal disk;
static uint32_t id_cursor;
static dew_result calculated;
static float surface;
static int32_t temperature, humidity, bmp_temp, pressure;
static uint8_t valid_mask, sd_online, disk_announced;

typedef struct {
    uint32_t kind, i, started, completed, late, missed, ms;
    int32_t first, second;
    dw_error error;
} message;
static QueueHandle_t events, jobs;
static StaticQueue_t events_ctl, jobs_ctl;
static uint8_t event_bytes[8 * sizeof(message)], job_bytes[4 * sizeof(dw_episode)];
static SemaphoreHandle_t journal_lock;
static StaticSemaphore_t journal_ctl;
static StaticTask_t tcbs[5], idle_tcb;
static StackType_t ntc_stack[160], bmp_stack[160], dht_stack[128];
static StackType_t app_stack[256], sd_stack[192], idle_stack[80];
static TaskHandle_t handles[5];
static uint64_t cpu_us[6];
static uint32_t switched_at, switches[6], sample_lost;
static uint8_t tx_bytes[512];
static volatile uint16_t tx_in, tx_out;
static volatile uint8_t want_nack;
static uint32_t now_us(void) { return dw_clock_us(); }
static void os_report(void);
static void app_task(void *);
static void sd_task(void *);
static void sensor_task(void *);

void dw_trace_out(void *tcb)
{
    uint32_t dt = now_us() - switched_at;
    for (unsigned i=0; i<6; i++)
        if (tcb == (i<5 ? (void *)&tcbs[i] : (void *)&idle_tcb)) cpu_us[i] += dt;
}
void dw_trace_in(void *tcb)
{
    switched_at = now_us();
    unsigned index = 5;
    for (unsigned i=0; i<5; i++) if (tcb == &tcbs[i]) index=i;
    switches[index]++;
    GPIOA->BSRR = 7u << (8+16);
    GPIOA->BSRR = (index & 7u) << 8;
}

void USART2_IRQHandler(void)
{
    uint32_t isr = USART2->ISR;
    BaseType_t woken = pdFALSE;
    if ((isr & USART_ISR_TXE_TXFNF) && (USART2->CR1 & USART_CR1_TXEIE_TXFNFIE)) {
        if (tx_out != tx_in) {
            USART2->TDR = tx_bytes[tx_out];
            tx_out = (tx_out + 1u) & 511u;
        } else USART2->CR1 &= ~USART_CR1_TXEIE_TXFNFIE;
    }
    if (isr & USART_ISR_ORE) {
        USART2->ICR = USART_ICR_ORECF;
        rx_overrun++;
    }
    if (isr & USART_ISR_RXNE_RXFNE) {
        uint8_t c = (uint8_t)USART2->RDR;
        uint16_t i = rx_in;
        uint16_t next = (i + 1u) & 127u;
        if (next == rx_out) {
            rx_dropped++;
        } else {
            rx_bytes[i] = c;
            if (c == '\n') rx_lf[i] = now_us();
            __DMB();
            rx_in = next;
            if (c == '\n' && handles[3]) vTaskNotifyGiveFromISR(handles[3], &woken);
        }
    }
    portYIELD_FROM_ISR(woken);
}

void runtime_paint_stack(void)
{
    paint_low = (uint32_t *)((uintptr_t)&_estack - (uintptr_t)&_Min_Stack_Size);
    paint_high = (uint32_t *)(__get_MSP() - 32u);
    for (uint32_t *p = paint_low; p < paint_high; p++) *p = UINT32_C(0x39e2bc15);
}

static void measure_stack(void)
{
    uint32_t *p = paint_low;
    while (p < paint_high && *p == UINT32_C(0x39e2bc15)) p++;
    uint32_t used = (uintptr_t)&_estack - (uintptr_t)p;
    if (used > stack_peak) stack_peak = used;
}

static void add(spread *s, uint32_t x)
{
    if (!s->n || x < s->lo) s->lo = x;
    if (x > s->hi) s->hi = x;
    s->n++;
    s->sum += x;
}

static void accounted(unsigned task, uint32_t start)
{
    uint32_t elapsed = now_us() - start;
    add(&spent[task], elapsed);
}

static void text(const char *s)
{
    while (*s && out_len < sizeof(output) - 2) output[out_len++] = *s++;
}

static void num(uint32_t value)
{
    char b[10];
    unsigned n = 0;
    do { b[n++] = (char)('0' + value % 10u); value /= 10u; } while (value);
    while (n && out_len < sizeof(output) - 2) output[out_len++] = b[--n];
}

static void kv(const char *key, uint32_t value) { text(" "); text(key); text("="); num(value); }
static void signed_kv(const char *key, int32_t value)
{
    text(" "); text(key); text("=");
    if (value < 0) text("-");
    num(value < 0 ? 0u - (uint32_t)value : (uint32_t)value);
}

static void send(void)
{
    output[out_len++] = '\r'; output[out_len++] = '\n';
    if (xTaskGetSchedulerState() != taskSCHEDULER_RUNNING) {
        if (HAL_UART_Transmit(&huart2,(uint8_t *)output,out_len,60) != HAL_OK) tx_fail++;
    } else {
        for (unsigned i=0;i<out_len;i++) {
            uint16_t next=(tx_in+1u)&511u;
            while (next==tx_out) vTaskDelay(1);
            tx_bytes[tx_in]=(uint8_t)output[i];
            taskENTER_CRITICAL();
            tx_in=next;
            USART2->CR1 |= USART_CR1_TXEIE_TXFNFIE;
            taskEXIT_CRITICAL();
        }
    }
    out_len = 0;
}

static int32_t centi(float value)
{
    return (int32_t)(value * 100.0f + (value < 0 ? -0.5f : 0.5f));
}

static uint8_t mask_at(uint32_t ms)
{
    uint8_t mask = 0;
    for (unsigned i = 0; i < 3; i++)
        if (dew_fresh(ms, sensor[i].last_ms, ages[i], sensor[i].valid))
            mask |= i == NTC ? 2 : i == BMP ? 4 : 1;
    return mask;
}

static void queue_end(dw_episode e)
{
    if (ending_n == 4) { lost_episodes++; return; }
    ending[ending_in] = e;
    ending_in = (ending_in + 1u) & 3u;
    ending_n++;
}

static void led(uint32_t ms)
{
    int on = risk.condition == DW_RISK ||
        (risk.condition == DW_APPROACH && (ms / 500u) % 2u == 0) ||
        (risk.condition == DW_DEGRADED && (ms / 125u) % 2u == 0);
    GPIOA->BSRR = on ? GPIO_PIN_5 : (uint32_t)GPIO_PIN_5 << 16;
}

static void evaluate(uint32_t completed)
{
    GPIOA->BSRR = GPIO_PIN_4;
    uint32_t start = now_us(), ms = HAL_GetTick();
    uint8_t valid = mask_at(ms);
    if (!dew_compute(temperature / 10.0f, humidity / 10.0f, surface,
                     (float)pressure, valid, &calculated)) {
        if (valid == DW_VALID_BITS) valid = 0;  /* out-of-domain combination */
    }
    dw_episode e;
    dw_condition previous = risk.condition;
    int event = dw_risk_step(&risk, ms, centi(calculated.margin_C), valid, &e);
    valid_mask = mask_at(ms);
    led(ms);
    uint32_t elapsed = now_us() - completed;
    if (elapsed < 10000000u) add(&eval_latency, elapsed);
    GPIOA->BSRR = (uint32_t)GPIO_PIN_4 << 16;
    if (event == DW_STARTED) {
        if (disk.complete || !sd_online) risk.current.id = ++id_cursor;
        checkpoint_at = ms;
    } else if (event == DW_FINISHED) {
        queue_end(e);
    }
    if (event || previous != risk.condition) {
        text("STATE"); kv("ms",ms); kv("us",start); kv("state",risk.condition);
        kv("event",event); kv("valid",valid); kv("eval_us",elapsed);
        signed_kv("margin",centi(calculated.margin_C)); send();
    }
    accounted(EVAL,start);
}

static void publish_sample(const message *m)
{
    unsigned i=m->i;
    channel *ch=&sensor[i];
    add(&ch->lateness,m->late);
    ch->missed+=m->missed;
    if (ch->prev_us) add(&ch->gap,m->started-ch->prev_us);
    ch->prev_us=m->started;
    uint32_t dt=m->completed-m->started;
    add(&ch->duration,dt); add(&spent[i],dt);
    if (i==NTC) { int32_t bits=m->first; memcpy(&surface,&bits,sizeof surface); }
    else if (i==BMP) { bmp_temp=m->first; pressure=m->second; }
    else { temperature=m->first; humidity=m->second; }
    ch->valid=!m->error;
    if (m->error) ch->errors++;
    else { ch->last_ms=m->ms; if (!ch->first_ms) ch->first_ms=m->ms; }
    evaluate(m->completed);
    if (m->error!=ch->error || ch->duration.n==1) {
        text("SENSOR "); text(names[i]); kv("ms",m->ms); kv("error",m->error);
        kv("duration_us",dt); kv("errors",ch->errors); send();
    }
    ch->error=m->error;
}

static void sensor_task(void *arg)
{
    unsigned i=(uintptr_t)arg;
    TickType_t last=xTaskGetTickCount();
    uint32_t due=HAL_GetTick()+(i==NTC?20u:i==BMP?50u:2500u);
    vTaskDelay(pdMS_TO_TICKS(i==NTC?20u:i==BMP?50u:2500u));
    last=xTaskGetTickCount();
    for (;;) {
        message m={.i=i,.started=now_us()};
        uint32_t ms=HAL_GetTick();
        m.late=ms>=due?ms-due:0;
        m.missed=m.late/periods[i];
        due+=(m.missed+1)*periods[i];
        if (i==NTC) {
            float value=0;
            GPIOA->BSRR=GPIO_PIN_1;
            m.error=sample_ntc(&value);
            GPIOA->BSRR=(uint32_t)GPIO_PIN_1<<16;
            memcpy(&m.first,&value,sizeof value);
        } else if (i==BMP) {
            sample_bmp_fault(want_nack);
            m.error=sample_bmp(&m.first,&m.second);
        } else {
            /* A TX-empty interrupt every UART byte can stretch a 26 us DHT
               pulse across the decoder threshold. RX and the OS tick remain
               enabled; buffered output resumes immediately after the frame. */
            USART2->CR1 &= ~USART_CR1_TXEIE_TXFNFIE;
            m.error=sample_dht(&m.first,&m.second);
            if (tx_out!=tx_in) USART2->CR1 |= USART_CR1_TXEIE_TXFNFIE;
        }
        m.completed=now_us(); m.ms=HAL_GetTick();
        if (xQueueSend(events,&m,0)!=pdTRUE) sample_lost++;
        xTaskNotifyGive(handles[3]);
        xTaskDelayUntil(&last,pdMS_TO_TICKS(periods[i]));
    }
}

/* Only the SD task mutates the journal.  Release its metadata mutex while
   the bus is waiting; memory commits resume after taking it back. */
static int sector_read(void *ctx,uint32_t sector,uint8_t *b)
{
    xSemaphoreGive(journal_lock);
    int ok=sd_read(ctx,sector,b);
    xSemaphoreTake(journal_lock,portMAX_DELAY);
    return ok;
}
static int sector_write(void *ctx,uint32_t sector,uint8_t *b)
{
    xSemaphoreGive(journal_lock);
    int ok=sd_write(ctx,sector,b);
    xSemaphoreTake(journal_lock,portMAX_DELAY);
    return ok;
}

static void schedule_storage(void)
{
    uint32_t ms=HAL_GetTick();
    if (!disk_announced || !sd_online) return;
    dw_episode e;
    if (ending_n) {
        e=ending[ending_out];
        if (xQueueSend(jobs,&e,0)==pdTRUE) {
            ending_out=(ending_out+1u)&3u; ending_n--;
        }
    } else if (risk.active && (int32_t)(ms-checkpoint_at)>=0) {
        e=risk.current;
        if (!e.id) risk.current.id=e.id=++id_cursor;
        if (xQueueSend(jobs,&e,0)==pdTRUE) checkpoint_at=ms+1000;
    }
}

static void storage_event(const message *m)
{
    if (m->kind==1) {
        sd_online=m->first; disk_announced=1; id_cursor=m->i;
        text("CARD"); kv("ok",sd_online); kv("init_us",m->completed); send();
        if (!sd_online) return;
        dw_episode pending=disk.open.episode;
        if (pending.id) {
            unsigned idx=(pending.id-1)%DW_JOURNAL_COUNT;
            if (disk.closed[idx].episode.id!=pending.id &&
                (int32_t)(pending.id-disk.closed[idx].episode.id)>0) {
                pending.flags=(pending.flags&~DW_OPEN)|DW_INTERRUPTED;
                queue_end(pending);
            }
        }
        text("JOURNAL"); kv("ready",1); kv("ms",m->ms); kv("id",m->i);
        kv("scan_errors",disk.errors); send();
    } else {
        uint32_t total=m->completed-m->started;
        if (m->first==DW_STORE_COMMIT) add(&commit_latency,total);
        text("SD"); kv("ms",m->ms); kv("ok",m->first==DW_STORE_COMMIT);
        kv("id",m->i); kv("flags",m->missed); kv("sequence",m->late);
        kv("sector",m->second); kv("us",total); kv("io_us",m->error); send();
    }
}

static void sd_task(void *unused)
{
    (void)unused;
    uint32_t init=now_us();
    int online=sd_init(&sample_card);
    if (online) {
        while (!disk.complete) {
            xSemaphoreTake(journal_lock,portMAX_DELAY);
            uint32_t start=now_us();
            dw_journal_step(&disk,&sample_card,sector_read,sector_write);
            add(&spent[STORE],now_us()-start);
            xSemaphoreGive(journal_lock);
            vTaskDelay(1);
        }
    }
    message m={.kind=1,.first=online,.i=disk.latest_id,
        .completed=now_us()-init,.ms=HAL_GetTick()};
    xQueueSend(events,&m,portMAX_DELAY); xTaskNotifyGive(handles[3]);
    for (;;) {
        dw_episode e;
        xQueueReceive(jobs,&e,portMAX_DELAY);
        uint32_t submitted=now_us();
        xSemaphoreTake(journal_lock,portMAX_DELAY);
        int accepted=dw_journal_submit(&disk,&e);
        xSemaphoreGive(journal_lock);
        if (!accepted) continue;
        int result;
        uint32_t io;
        do {
            uint32_t start=now_us();
            xSemaphoreTake(journal_lock,portMAX_DELAY);
            int closed=disk.phase==1 && !(disk.pending.episode.flags&DW_OPEN);
            if (closed) GPIOA->BSRR=GPIO_PIN_7;
            result=dw_journal_step(&disk,&sample_card,sector_read,sector_write);
            if (closed) GPIOA->BSRR=(uint32_t)GPIO_PIN_7<<16;
            xSemaphoreGive(journal_lock);
            io=now_us()-start;
            add(&spent[STORE],io);
            if (result==DW_STORE_WROTE) vTaskDelay(1);
        } while (result==DW_STORE_WROTE);
        m=(message){.kind=2,.i=e.id,.started=submitted,.completed=now_us(),
            .late=disk.pending.sequence,.missed=e.flags,.ms=HAL_GetTick(),
            .first=result,.second=DW_JOURNAL_FIRST+disk.target,.error=(dw_error)io};
        xQueueSend(events,&m,portMAX_DELAY); xTaskNotifyGive(handles[3]);
    }
}

static void metric(const char *name,const spread *s)
{
    taskENTER_CRITICAL();
    spread snapshot=*s;
    taskEXIT_CRITICAL();
    s=&snapshot;
    text("STAT "); text(name); kv("n",s->n); kv("min",s->lo);
    kv("avg",s->n ? (uint32_t)(s->sum / s->n) : 0); kv("max",s->hi); send();
}

static void stats(void)
{
    for (unsigned i = 0; i < TASKS; i++) metric(names[i],&spent[i]);
    for (unsigned i = 0; i < 3; i++) {
        text("PERIOD "); text(names[i]); kv("n",sensor[i].gap.n);
        kv("min_us",sensor[i].gap.lo); kv("max_us",sensor[i].gap.hi);
        kv("avg_us",sensor[i].gap.n ? (uint32_t)(sensor[i].gap.sum/sensor[i].gap.n) : 0);
        kv("late_ms",sensor[i].lateness.hi); kv("missed",sensor[i].missed);
        kv("first_ms",sensor[i].first_ms); kv("errors",sensor[i].errors); send();
    }
    metric("eval_latency",&eval_latency); metric("reply_latency",&reply_latency);
    metric("commit_latency",&commit_latency); metric("export_duration",&export_duration);
}

static void mem(void)
{
    measure_stack();
    text("MEM"); kv("stack",stack_peak); kv("reserve",(uintptr_t)&_Min_Stack_Size);
    kv("heap",0); kv("rx",sizeof(rx_bytes)+sizeof(rx_lf));
    kv("journal",sizeof(disk)); kv("export",sizeof(export_copy)); send();
}

static void live(const char *name)
{
    uint32_t ms = HAL_GetTick();
    text(name); kv("ms",ms); kv("state",risk.condition); kv("valid",valid_mask);
    signed_kv("surface",centi(surface)); signed_kv("dew",centi(calculated.dew_C));
    signed_kv("margin",centi(calculated.margin_C)); signed_kv("w",centi(calculated.mixing_g_kg));
    kv("pressure",pressure); kv("ntc_age",ms-sensor[NTC].last_ms);
    kv("bmp_age",ms-sensor[BMP].last_ms); kv("dht_age",ms-sensor[DHT].last_ms);
    kv("errors",sensor[0].errors+sensor[1].errors+sensor[2].errors);
    kv("ore",rx_overrun); kv("drop",rx_dropped);
}

static void reply(uint32_t rx, int discard)
{
    uint32_t start = now_us();
    int more = 0;
    if (discard) text("ERR line_overflow");
    else if (!strcmp(command,"status")) live("STATUS");
    else if (!strcmp(command,"identity")) text("BUILD id=" DW_BUILD_ID);
    else if (!strcmp(command,"limits")) text("LIMITS approach=200 dry=300 risk=0 clear=100 hold_ms=5000");
    else if (!strcmp(command,"episodes") || !strcmp(command,"export")) {
        if (export_running) text("ERR export_busy");
        else if (!disk.complete) text("ERR journal_unavailable");
        else {
            xSemaphoreTake(journal_lock,portMAX_DELAY);
            export_n = dw_journal_export(&disk,export_copy);
            xSemaphoreGive(journal_lock);
            export_i = 0; export_running = 1; export_at = rx;
            text("EPISODES"); kv("count",export_n);
        }
    } else if (!strcmp(command,"stats") || !strcmp(command,"STATS")) { text("ACK stats"); more = 1; }
    else if (!strcmp(command,"mem") || !strcmp(command,"MEM")) { text("ACK mem"); more = 2; }
    else if (!strcmp(command,"nack")) { want_nack=1; text("ACK nack"); }
    else if (!strcmp(command,"recover")) { want_nack=0; text("ACK recover"); }
    else if (!strcmp(command,"TASKS") || !strcmp(command,"tasks")) { text("ACK tasks"); more=3; }
    else text("ERR unknown");
    uint32_t latency = now_us() - rx;
    add(&reply_latency,latency);
    kv("lf_us",rx); kv("reply_us",latency); send();
    if (more == 1) stats();
    if (more == 2) { mem(); os_report(); }
    if (more == 3) os_report();
    accounted(CLI,start);
}

static int cli(void)
{
    if (seen_loss != rx_dropped + rx_overrun) {
        seen_loss = rx_dropped + rx_overrun;
        command_discard = 1;
    }
    for (unsigned budget = 0; budget < 64 && rx_out != rx_in; budget++) {
        uint16_t i = rx_out;
        uint8_t c = rx_bytes[i];
        uint32_t lf = c == '\n' ? rx_lf[i] : 0;
        __DMB();
        rx_out = (i + 1u) & 127u;
        if (c == '\r') continue;
        if (c == '\n') {
            command[command_len] = 0;
            reply(lf,command_discard);
            command_len = command_discard = 0;
            return 1;
        }
        if (!c || command_len == sizeof(command)-1) command_discard = 1;
        else if (!command_discard) command[command_len++] = (char)c;
    }
    return 0;
}

static int export_step(void)
{
    if (!export_running) return 0;
    uint32_t start = now_us();
    if (export_i < export_n) {
        const dw_episode *e = &export_copy[export_i++];
        text("EP"); kv("id",e->id); kv("start",e->start_ms); kv("duration",e->duration_ms);
        kv("peak",e->peak_cC); kv("flags",e->flags); send();
    } else {
        text("END"); kv("count",export_n); kv("export_us",now_us()-export_at); send();
        add(&export_duration,now_us()-export_at);
        export_running = 0;
    }
    accounted(CLI,start);
    return 1;
}

static void report(void)
{
    uint32_t start = now_us(), ms = HAL_GetTick();
    next_report += ((ms - next_report) / 1000u + 1u) * 1000u;
    measure_stack();
    live("LIVE"); kv("n",++report_seq); kv("sd_err",disk.errors); kv("lost",lost_episodes);
    send();
    text("CLOCK"); kv("ms",ms); kv("us",start); kv("wraps",start/1000u);
    kv("clamp",dw_clock_clamps);
    kv("stack",stack_peak); kv("heap",0); kv("tx_err",tx_fail);
    kv("busy_pm",start != boot_us ? 1000u-(uint32_t)(cpu_us[5]*1000u/(start-boot_us)) : 0);
    send();
    accounted(REPORT,start);
}

static void os_report(void)
{
    static const char *const task_names[]={"ntc","bmp","dht","app","sd","IDLE"};
    static const uint16_t words[]={160,160,128,256,192,80};
    for (unsigned i=0;i<6;i++) {
        taskENTER_CRITICAL();
        uint64_t us=cpu_us[i]; uint32_t count=switches[i];
        taskEXIT_CRITICAL();
        TaskHandle_t h=i<5?handles[i]:xTaskGetIdleTaskHandle();
        text("TASK"); text(" name="); text(task_names[i]); kv("us",(uint32_t)us);
        kv("switches",count); kv("free_words",uxTaskGetStackHighWaterMark(h));
        kv("reserve_words",words[i]); kv("priority",uxTaskPriorityGet(h)); send();
    }
    text("OS"); kv("tick_hz",configTICK_RATE_HZ); kv("ticks",dw_tick_count);
    kv("tick_us",dw_tick_total_us); kv("tick_max_us",dw_tick_max_us);
    kv("sample_lost",sample_lost); kv("heap",0); kv("stack_check",configCHECK_FOR_STACK_OVERFLOW); send();
}

static void app_task(void *unused)
{
    (void)unused;
    for (;;) {
        uint32_t t=now_us();
        if (last_loop) add(&spent[LOOP],t-last_loop);
        last_loop=t;
        message m;
        while (xQueueReceive(events,&m,0)==pdTRUE) {
            if (!m.kind) publish_sample(&m); else storage_event(&m);
        }
        uint32_t ms=HAL_GetTick();
        if (mask_at(ms)!=valid_mask) evaluate(now_us());
        led(ms);
        cli(); schedule_storage(); export_step();
        if ((int32_t)(HAL_GetTick()-next_report)>=0) report();
        if (rx_in!=rx_out || export_running) vTaskDelay(1);
        else ulTaskNotifyTake(pdTRUE,pdMS_TO_TICKS(10)+1);
    }
}

void runtime_start(void)
{
    dw_clock_start();
    HAL_NVIC_SetPriority(USART2_IRQn,3,0);
    HAL_NVIC_EnableIRQ(USART2_IRQn);
    USART2->CR1 |= USART_CR1_RXNEIE_RXFNEIE;
    USART2->CR3 |= USART_CR3_EIE;
    sample_init();
    boot_us=now_us(); next_report=HAL_GetTick()+1000;
    events=xQueueCreateStatic(8,sizeof(message),event_bytes,&events_ctl);
    jobs=xQueueCreateStatic(4,sizeof(dw_episode),job_bytes,&jobs_ctl);
    journal_lock=xSemaphoreCreateMutexStatic(&journal_ctl);
    configASSERT(events && jobs && journal_lock);
    handles[0]=xTaskCreateStatic(sensor_task,"ntc",160,(void *)NTC,4,ntc_stack,&tcbs[0]);
    handles[1]=xTaskCreateStatic(sensor_task,"bmp",160,(void *)BMP,2,bmp_stack,&tcbs[1]);
    handles[2]=xTaskCreateStatic(sensor_task,"dht",128,(void *)DHT,5,dht_stack,&tcbs[2]);
    handles[3]=xTaskCreateStatic(app_task,"app",256,0,3,app_stack,&tcbs[3]);
    handles[4]=xTaskCreateStatic(sd_task,"sd",192,0,1,sd_stack,&tcbs[4]);
    text("BOOT DewWindow lab4 id=" DW_BUILD_ID); kv("ms",HAL_GetTick());
    kv("sysclk",SystemCoreClock); kv("baud",115200); send();
    vTaskStartScheduler();
    dw_assert("scheduler",0);
}

void runtime_step(void) {}

void vApplicationGetIdleTaskMemory(StaticTask_t **tcb,StackType_t **stack,uint32_t *size)
{
    *tcb=&idle_tcb; *stack=idle_stack; *size=80;
}

static void fatal(const char *reason)
{
    __disable_irq();
    const char *p="FATAL ";
    while (*p) { while (!(USART2->ISR&USART_ISR_TXE_TXFNF)) {} USART2->TDR=*p++; }
    while (*reason) { while (!(USART2->ISR&USART_ISR_TXE_TXFNF)) {} USART2->TDR=*reason++; }
    while (!(USART2->ISR&USART_ISR_TXE_TXFNF)) {} USART2->TDR='\n';
    for (;;) {}
}
void dw_assert(const char *file,unsigned line) { (void)file; (void)line; fatal("assert"); }
void vApplicationStackOverflowHook(TaskHandle_t task,char *name) { (void)task; fatal(name); }
