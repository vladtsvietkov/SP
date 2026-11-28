#include "i2c_async.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

/* Open-drain samples for a three-byte transaction with a responding slave. */
typedef struct {
    int scl, sda, hold_scl, hold_sda, started;
    unsigned rising_edges;
    uint8_t bytes[3];
} Wire;

static void set_scl(void *ctx, int release) {
    Wire *w=ctx;
    if(!w->scl&&release&&!w->hold_scl&&w->started){
        unsigned edge=w->rising_edges++;
        if(edge<27U&&edge%9U<8U){
            unsigned index=edge/9U;
            w->bytes[index]=(uint8_t)((w->bytes[index]<<1)|w->sda);
        }
    }
    w->scl=release;
}

static void set_sda(void *ctx, int release) {
    Wire *w=ctx;
    if(w->scl&&!w->hold_scl&&w->sda&&!release&&!w->hold_sda)
        w->started=1;
    if(w->scl&&!w->hold_scl&&!w->sda&&release)
        w->started=0;
    w->sda=release;
}

static int read_scl(void *ctx) {
    Wire *w=ctx;
    return w->scl&&!w->hold_scl;
}

static int read_sda(void *ctx) {
    Wire *w=ctx;
    int ack=w->started&&w->rising_edges&&w->rising_edges%9U==0;
    return w->sda&&!w->hold_sda&&!ack;
}

static unsigned run_write(dw_i2c_async *transaction, uint32_t start) {
    const uint8_t value=0x2e;
    dw_i2c_request(transaction,0xf4,&value,1,0,start);
    for(unsigned elapsed=0;elapsed<=1500;elapsed+=5){
        if(dw_i2c_tick(transaction,start+elapsed))return elapsed;
    }
    assert(0 && "Host bus transaction did not finish within the test window");
    return 0;
}

int main(void) {
    Wire wire={.scl=1,.sda=1,.hold_sda=1};
    dw_i2c_async transaction;
    dw_i2c_pins pins={&wire,set_scl,set_sda,read_scl,read_sda};
    dw_i2c_init(&transaction,pins);

    unsigned sda=run_write(&transaction,0);
    assert(transaction.error==DW_BUS_ERROR&&sda<=30&&wire.scl&&wire.sda);
    wire.hold_sda=0;
    wire.hold_scl=1;
    unsigned scl=run_write(&transaction,1000);
    assert(transaction.error==DW_TIMEOUT&&scl>=100&&scl<=230&&wire.scl&&wire.sda);

    wire.hold_scl=0;
    wire.started=0;
    wire.rising_edges=0;
    unsigned recovered=run_write(&transaction,2000);
    const uint8_t expected[]={0xee,0xf4,0x2e};
    assert(transaction.error==DW_OK&&memcmp(expected,wire.bytes,sizeof(expected))==0);
    assert(wire.scl&&wire.sda&&!wire.started);
    printf("I2C GPIO model PASS: SDA held error at %u us, SCL held timeout at %u us, "
           "ACKed BMP write after releasing both at %u us (simulated host time)\n",
           sda,scl,recovered);
}
