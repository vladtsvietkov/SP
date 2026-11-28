#include "runtime.h"
#include "board.h"
#include "sampling.h"
#include "dew.h"
#include "journal.h"
#include <string.h>

extern UART_HandleTypeDef huart2;
extern uint32_t _estack, _Min_Stack_Size;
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
static uint32_t clock_last, clock_clamps;
static uint32_t boot_us, last_loop, next_report, report_seq;
static uint64_t work_us;
static uint32_t *paint_low, *paint_high;
static uint32_t stack_peak;
static volatile uint32_t rx_overrun, rx_dropped;
static volatile uint16_t rx_in, rx_out;
static uint8_t rx_bytes[256];
static uint32_t rx_lf[256];
static char command[64], output[384];
static unsigned command_len, out_len;
static int command_discard, export_running;
static uint32_t seen_loss, tx_fail, export_at, commit_at, checkpoint_at;
static dw_episode export_copy[DW_JOURNAL_COUNT], ending[4];
static unsigned export_n, export_i, ending_in, ending_out, ending_n, lost_episodes;
static dw_risk risk;
static dw_journal disk;
static uint32_t id_cursor;
static dew_result calculated;
static float surface;
static int32_t temperature, humidity, bmp_temp, pressure;
static uint8_t valid_mask, sd_online, disk_announced;

static uint32_t now_us(void)
{
    uint32_t mask = __get_PRIMASK();
    __disable_irq();
    uint32_t ms = HAL_GetTick();
    uint32_t value = SysTick->VAL;
    if (SCB->ICSR & SCB_ICSR_PENDSTSET_Msk) {
        ms++;
        value = SysTick->VAL;
    }
    uint32_t reload = SysTick->LOAD;
    uint32_t phase = value && value <= reload ? (reload-value)/48u : 0;
    uint32_t ticks = ms*1000u + phase;
    /* A sample exactly at counter reload can read zero; bound the timestamp
       to the last observation without allowing a uint32 underflow in metrics. */
    if ((int32_t)(ticks-clock_last) < 0) { ticks = clock_last; clock_clamps++; }
    clock_last = ticks;
    __set_PRIMASK(mask);
    return ticks;
}

void USART2_IRQHandler(void)
{
    uint32_t isr = USART2->ISR;
    if (isr & USART_ISR_ORE) {
        USART2->ICR = USART_ICR_ORECF;
        rx_overrun++;
    }
    if (isr & USART_ISR_RXNE_RXFNE) {
        uint8_t c = (uint8_t)USART2->RDR;
        uint16_t i = rx_in;
        uint16_t next = (i + 1u) & 255u;
        if (next == rx_out) {
            rx_dropped++;
        } else {
            rx_bytes[i] = c;
            if (c == '\n') rx_lf[i] = now_us();
            __DMB();
            rx_in = next;
        }
    }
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
    work_us += elapsed;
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
    if (HAL_UART_Transmit(&huart2, (uint8_t *)output, out_len, 60) != HAL_OK) tx_fail++;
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

static void sample(unsigned i)
{
    channel *ch = &sensor[i];
    uint32_t ms = HAL_GetTick(), start = now_us();
    uint32_t late = ms - ch->due, skipped = late / periods[i];
    ch->due += (skipped + 1u) * periods[i];
    ch->missed += skipped;
    add(&ch->lateness, late);
    if (ch->prev_us) add(&ch->gap, start - ch->prev_us);
    ch->prev_us = start;
    dw_error e;
    if (i == NTC) {
        GPIOA->BSRR = GPIO_PIN_1;
        e = sample_ntc(&surface);
        GPIOA->BSRR = (uint32_t)GPIO_PIN_1 << 16;
    } else if (i == BMP) {
        e = sample_bmp(&bmp_temp,&pressure);
    } else {
        e = sample_dht(&temperature,&humidity);
    }
    uint32_t done = now_us();
    add(&ch->duration,done-start);
    add(&spent[i],done-start);
    work_us += done-start;
    ch->valid = !e;
    if (e) ch->errors++;
    else {
        ch->last_ms = HAL_GetTick();
        if (!ch->first_ms) ch->first_ms = ch->last_ms;
    }
    evaluate(done);
    if (e != ch->error || ch->duration.n == 1) {
        text("SENSOR "); text(names[i]); kv("ms",HAL_GetTick()); kv("error",e);
        kv("duration_us",done-start); kv("errors",ch->errors); send();
    }
    ch->error = e;
}

static int sector_read(void *ctx,uint32_t sector,uint8_t *b) { return sd_read(ctx,sector,b); }
static int sector_write(void *ctx,uint32_t sector,uint8_t *b) { return sd_write(ctx,sector,b); }

static int storage(void)
{
    if (!sd_online) return 0;
    uint32_t ms = HAL_GetTick();
    if (disk.complete && !disk.phase) {
        dw_episode *e = 0;
        if (ending_n) e = &ending[ending_out];
        else if (risk.active && (int32_t)(ms - checkpoint_at) >= 0) e = &risk.current;
        if (!e) return 0;
        if (!e->id) e->id = ++id_cursor;
        if (!dw_journal_submit(&disk,e)) return 0;
        if (ending_n) { ending_out = (ending_out + 1u) & 3u; ending_n--; }
        else checkpoint_at = ms + 1000;
        commit_at = now_us();
    }
    uint32_t start = now_us();
    int closed_write = disk.phase == 1 && !(disk.pending.episode.flags & DW_OPEN);
    if (closed_write) GPIOA->BSRR = GPIO_PIN_7;
    int result = dw_journal_step(&disk,&sample_card,sector_read,sector_write);
    if (closed_write) GPIOA->BSRR = (uint32_t)GPIO_PIN_7 << 16;
    uint32_t elapsed = now_us() - start;
    if (disk.complete && !disk_announced) {
        disk_announced = 1;
        id_cursor = disk.latest_id;
        dw_episode pending = disk.open.episode;
        if (pending.id) {
            unsigned idx = (pending.id - 1) % DW_JOURNAL_COUNT;
            if (disk.closed[idx].episode.id != pending.id &&
                (int32_t)(pending.id - disk.closed[idx].episode.id) > 0) {
                pending.flags = (pending.flags & ~DW_OPEN) | DW_INTERRUPTED;
                queue_end(pending);
            }
        }
        text("JOURNAL"); kv("ready",1); kv("ms",HAL_GetTick()); kv("id",disk.latest_id);
        kv("scan_errors",disk.errors); send();
    }
    if (result == DW_STORE_COMMIT || result == DW_STORE_ERROR) {
        uint32_t total = now_us() - commit_at;
        if (result == DW_STORE_COMMIT) add(&commit_latency,total);
        text("SD"); kv("ms",HAL_GetTick()); kv("ok",result == DW_STORE_COMMIT);
        kv("id",disk.pending.episode.id); kv("flags",disk.pending.episode.flags);
        kv("sequence",disk.pending.sequence); kv("sector",DW_JOURNAL_FIRST+disk.target);
        kv("us",total); kv("io_us",elapsed); send();
    }
    accounted(STORE,start);
    return 1;
}

static void metric(const char *name,const spread *s)
{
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
            export_n = dw_journal_export(&disk,export_copy);
            export_i = 0; export_running = 1; export_at = rx;
            text("EPISODES"); kv("count",export_n);
        }
    } else if (!strcmp(command,"stats") || !strcmp(command,"STATS")) { text("ACK stats"); more = 1; }
    else if (!strcmp(command,"mem") || !strcmp(command,"MEM")) { text("ACK mem"); more = 2; }
    else if (!strcmp(command,"nack")) { sample_bmp_fault(1); text("ACK nack"); }
    else if (!strcmp(command,"recover")) { sample_bmp_fault(0); text("ACK recover"); }
    else text("ERR unknown");
    uint32_t latency = now_us() - rx;
    add(&reply_latency,latency);
    kv("lf_us",rx); kv("reply_us",latency); send();
    if (more == 1) stats();
    if (more == 2) mem();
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
        rx_out = (i + 1u) & 255u;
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
    kv("clamp",clock_clamps);
    kv("stack",stack_peak); kv("heap",0); kv("tx_err",tx_fail);
    kv("busy_pm",start != boot_us ? (uint32_t)((work_us*1000u)/(start-boot_us)) : 0);
    send();
    accounted(REPORT,start);
}

void runtime_start(void)
{
    HAL_NVIC_SetPriority(SysTick_IRQn,0,0);
    HAL_NVIC_SetPriority(USART2_IRQn,1,0);
    HAL_NVIC_EnableIRQ(USART2_IRQn);
    USART2->CR1 |= USART_CR1_RXNEIE_RXFNEIE;
    USART2->CR3 |= USART_CR3_EIE;
    boot_us = now_us();
    sample_init();
    uint32_t ms = HAL_GetTick();
    sensor[NTC].due = ms + 20;
    sensor[BMP].due = ms + 50;
    sensor[DHT].due = ms + 2500;
    next_report = ms + 1000;
    text("BOOT DewWindow lab3 id=" DW_BUILD_ID); kv("ms",ms);
    kv("sysclk",SystemCoreClock); kv("baud",115200); send();
    uint32_t init = now_us();
    sd_online = sd_init(&sample_card);
    text("CARD"); kv("ok",sd_online); kv("init_us",now_us()-init); send();
}

void runtime_step(void)
{
    uint32_t t = now_us();
    if (last_loop) add(&spent[LOOP],t-last_loop);
    last_loop = t;
    int worked = 0;
    for (unsigned i = 0; i < 3; i++) {
        if ((int32_t)(HAL_GetTick() - sensor[i].due) >= 0) { sample(i); worked = 1; }
    }
    uint32_t ms = HAL_GetTick();
    if (mask_at(ms) != valid_mask) evaluate(now_us());
    led(ms);
    worked |= cli();
    worked |= storage();
    worked |= export_step();
    if ((int32_t)(HAL_GetTick()-next_report) >= 0) { report(); worked = 1; }
    if (!worked) {
        uint32_t tick = HAL_GetTick();
        while (HAL_GetTick() == tick && rx_in == rx_out) {}
    }
}
