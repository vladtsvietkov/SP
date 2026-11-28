#include <wokwi-api.h>
#include <string.h>

static pin_t ntc, adc, event, sda, scl, dht;
static timer_t ticker, during_write;
static uart_dev_t uart;
static uint32_t mode, end_ms, rng = 0x63d931u, cold_until, last_slot, last_ms;
static unsigned cold, seeded, final_cmd, fault_bits, flooded_write;
static unsigned metric_checkpoint;
static uint8_t flood[896];

static uint32_t ms(void) { return (uint32_t)(get_sim_nanos() / 1000000u); }

static void command(const char *s)
{
    uart_write(uart,(uint8_t *)s,(uint32_t)strlen(s));
}

static void cold_input(int enabled)
{
    cold = enabled;
    pin_dac_write(adc, enabled ? 3.122f : pin_adc_read(ntc));
    pin_write(event, enabled ? HIGH : LOW);
}

static void begin_cold(void *unused)
{
    (void)unused;
    cold_input(1);
    cold_until = ms()+1800;
}

static void closed_write(void *unused, pin_t pin, uint32_t value)
{
    (void)unused; (void)pin; (void)value;
    if (mode == 4 && ms() >= 20000 && !flooded_write) {
        flooded_write = 1;
        uart_write(uart,flood,sizeof(flood));
    }
    if (mode != 3 || !seeded || cold || ms() >= end_ms-7500) return;
    rng = rng*1664525u + 1013904223u;
    timer_start(during_write,2000u + rng%33000u,false);
}

static void tick(void *unused)
{
    (void)unused;
    uint32_t t = ms();
    if (!cold && (t%100u < 10u)) {
        float v = mode == 6 && t >= 5500 && t < 9500 ? 2.937f : pin_adc_read(ntc);
        pin_dac_write(adc,v);
    }
    if (mode == 2) {
        int active = t >= 20000 && t < end_ms-1000 && (t-20000)%120000 < 20000;
        if (active != (int)cold) cold_input(active);
        if (t >= 60000 && t < end_ms && t/60000 != last_slot) {
            last_slot = t/60000;
            command(last_slot%10 ? "status\n" : "export\n");
        }
    }
    if (mode == 3) {
        if (!seeded && t >= 8000) { seeded = 1; begin_cold(0); }
        if (cold && t >= cold_until) cold_input(0);
        if (t >= 7000 && t < end_ms && t/100 != last_slot) {
            last_slot = t/100;
            command(last_slot%200 ? "status\n" : "export\n");
        }
    }
    if (mode == 4) {
        static const uint32_t checkpoints[] = {55000,79500,99500,119500,139500,159500,179500};
        int checkpoint_due = metric_checkpoint < sizeof(checkpoints)/sizeof(checkpoints[0]) &&
            t >= checkpoints[metric_checkpoint];
        unsigned bits = (t >= 25000 && t < 32000 ? 1u : 0u) |
            (t >= 42000 && t < 45000 ? 2u : 0u) |
            (t >= 14000 && t < 17500 ? 4u : 0u);
        if (bits != fault_bits) {
            pin_mode(sda,bits&1u ? OUTPUT_LOW : INPUT);
            pin_mode(scl,bits&2u ? OUTPUT_LOW : INPUT);
            pin_mode(dht,bits&4u ? OUTPUT_LOW : INPUT);
            fault_bits = bits;
        }
        if (t >= 9000 && t < 22000 && !cold) cold_input(1);
        if (cold && t >= 22000) cold_input(0);
        if (t >= 60000 && t < 180000) {
            static const unsigned periods[] = {1000,200,100,50,20,10};
            unsigned step = (t-60000)/20000;
            if (t-last_ms >= periods[step]) { last_ms=t; if (!checkpoint_due) command("status\n"); }
        }
        if (checkpoint_due) { command("stats\nmem\n"); metric_checkpoint++; }
        if (t >= 190000 && t < 190010) uart_write(uart,flood,sizeof(flood));
    }
    if (mode == 5 && !cold && t >= 6500) cold_input(1);
    if (mode == 6 && t >= 1800 && fault_bits) {
        pin_mode(sda,INPUT);
        fault_bits = 0;
    }
    if (mode == 7) {
        if ((t >= 5510 && t < 5520) || (t >= 5790 && t < 5800)
                || (t >= 6470 && t < 6480)) command("nack\n");
        if ((t >= 9110 && t < 9120) || (t >= 9480 && t < 9490)) command("recover\n");
    }
    if (mode != 2 && t >= 4400 && t < 4410) command("limits\n");
    if (mode == 4 && t >= 5000 && t < 5010) command("unknown\n");
    if (mode == 4 && t >= 5200 && t < 5210)
        command("abcdefghijklmnopqrstuvwxyzabcdefghijklmnopqrstuvwxyzabcdefghijkl\n");
    if (mode == 4 && t >= 47000 && t < 47010) command("nack\n");
    if (mode == 4 && t >= 51000 && t < 51010) command("recover\n");
    if (mode == 4 && t >= 54000 && t < 54010) command("episodes\n");
    if (t >= end_ms + 1200 && final_cmd == 0) {
        command("identity\n"); final_cmd++;
    } else if (t >= end_ms + 2200 && final_cmd == 1) {
        command("stats\n"); final_cmd++;
    } else if (t >= end_ms + 3200 && final_cmd == 2) {
        command("mem\n"); final_cmd++;
    } else if (t >= end_ms + 4200 && final_cmd == 3) {
        command("export\n"); final_cmd++;
    }
}

void chip_init(void)
{
    mode = attr_read(attr_init("mode",1));
    end_ms = attr_read(attr_init("durationMs",300000));
    ntc = pin_init("NTC_IN",ANALOG);
    adc = pin_init("ADC_OUT",ANALOG);
    pin_dac_write(adc,2.5556f);
    event = pin_init("EVENT",OUTPUT_LOW);
    pin_t write = pin_init("WRITE",INPUT);
    sda = pin_init("SDA",mode == 6 ? OUTPUT_LOW : INPUT);
    fault_bits = mode == 6;
    scl = pin_init("SCL",INPUT);
    dht = pin_init("DHT",INPUT);
    /* VS Code's simulator looks up both pins even for a TX-only fixture. */
    uart_config_t config = {.rx=pin_init("RX_UNUSED",INPUT_PULLUP),
                            .tx=pin_init("TX",INPUT_PULLUP),.baud_rate=115200};
    uart = uart_init(&config);
    for (unsigned i=0; i<sizeof(flood); i++) flood[i]="status\n"[i%7];
    const timer_config_t trigger = {.callback=begin_cold};
    during_write = timer_init(&trigger);
    const pin_watch_config_t watch = {.edge=RISING,.pin_change=closed_write};
    pin_watch(write,&watch);
    const timer_config_t clock = {.callback=tick};
    ticker = timer_init(&clock);
    timer_start(ticker,10000,true);
}
