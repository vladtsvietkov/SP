#include "i2c_async.h"
#include <string.h>
enum { OFF,START_RELEASE,START_CHECK,START_LOW,TX_SETUP,TX_HIGH,TX_SAMPLE,TX_LOW,
       ACK_SETUP,ACK_HIGH,ACK_SAMPLE,ACK_LOW,RX_SETUP,RX_HIGH,RX_SAMPLE,RX_LOW,
       RXACK_SETUP,RXACK_HIGH,RXACK_SAMPLE,RXACK_LOW,STOP_LOW,STOP_HIGH,STOP_CHECK };
#define SCL(x) b->pins.scl(b->pins.ctx,(x))
#define SDA(x) b->pins.sda(b->pins.ctx,(x))
static void transmit(dw_i2c_async *b,uint8_t byte) { b->byte=byte;b->bit=7;b->state=TX_SETUP; }
static void stop(dw_i2c_async *b,dw_error e) { b->error=e;b->state=STOP_LOW; }
static int high(dw_i2c_async *b,uint32_t now) {
    if(b->pins.get_scl(b->pins.ctx))return 1;
    if(now-b->high_us>=100U)stop(b,DW_TIMEOUT);
    return 0;
}
void dw_i2c_init(dw_i2c_async *b,dw_i2c_pins p) { memset(b,0,sizeof(*b));b->pins=p;b->address=0x77; }
void dw_i2c_request(dw_i2c_async *b,uint8_t reg,uint8_t const *data,unsigned n,int read,uint32_t now) {
    b->began_us=now;b->reg=reg;b->length=(uint8_t)n;b->read=(uint8_t)read;
    b->index=b->stage=0;b->error=DW_OK;
    if(!read&&n<=sizeof(b->data))memcpy(b->data,data,n);
    b->state=START_RELEASE;
    if(!n||n>sizeof(b->data))stop(b,DW_RANGE);
}
int dw_i2c_tick(dw_i2c_async *b,uint32_t now) {
    if(b->state==OFF)return 0;
    if(now-b->began_us>200000U){b->error=DW_TIMEOUT;b->state=OFF;SCL(1);SDA(1);return 1;}
    switch(b->state) {
    case START_RELEASE:SDA(1);SCL(1);b->high_us=now;b->state=START_CHECK;break;
    case START_CHECK:
        if(!high(b,now))break;
        if(!b->pins.get_sda(b->pins.ctx)){stop(b,DW_BUS_ERROR);break;}
        SDA(0);b->state=START_LOW;break;
    case START_LOW:SCL(0);transmit(b,(uint8_t)((b->address<<1)|(b->stage==2)));break;
    case TX_SETUP:SDA((b->byte>>b->bit)&1u);b->state=TX_HIGH;break;
    case TX_HIGH:SCL(1);b->high_us=now;b->state=TX_SAMPLE;break;
    case TX_SAMPLE:if(high(b,now))b->state=TX_LOW;break;
    case TX_LOW:SCL(0);if(b->bit--!=0)b->state=TX_SETUP;else b->state=ACK_SETUP;break;
    case ACK_SETUP:SDA(1);b->state=ACK_HIGH;break;
    case ACK_HIGH:SCL(1);b->high_us=now;b->state=ACK_SAMPLE;break;
    case ACK_SAMPLE:
        if(!high(b,now))break;
        if(b->pins.get_sda(b->pins.ctx))b->error=DW_NACK;
        b->state=ACK_LOW;break;
    case ACK_LOW:
        SCL(0);
        if(b->error){stop(b,b->error);break;}
        if(b->stage==0){b->stage=1;transmit(b,b->reg);}
        else if(b->stage==1&&b->read){b->stage=2;b->state=START_RELEASE;}
        else if(b->stage==2&&b->read){b->byte=0;b->bit=7;b->state=RX_SETUP;}
        else if(b->index<b->length){transmit(b,b->data[b->index++]);b->stage=3;}
        else stop(b,DW_OK);
        break;
    case RX_SETUP:SDA(1);b->state=RX_HIGH;break;
    case RX_HIGH:SCL(1);b->high_us=now;b->state=RX_SAMPLE;break;
    case RX_SAMPLE:
        if(!high(b,now))break;
        b->byte=(uint8_t)((b->byte<<1)|b->pins.get_sda(b->pins.ctx));b->state=RX_LOW;break;
    case RX_LOW:
        SCL(0);
        if(b->bit--!=0)b->state=RX_HIGH;
        else {b->data[b->index++]=b->byte;b->state=RXACK_SETUP;}
        break;
    case RXACK_SETUP:SDA(b->index==b->length);b->state=RXACK_HIGH;break;
    case RXACK_HIGH:SCL(1);b->high_us=now;b->state=RXACK_SAMPLE;break;
    case RXACK_SAMPLE:if(high(b,now))b->state=RXACK_LOW;break;
    case RXACK_LOW:
        SCL(0);
        if(b->index==b->length)stop(b,DW_OK);
        else {b->bit=7;b->byte=0;b->state=RX_SETUP;}
        break;
    case STOP_LOW:SCL(0);SDA(0);b->state=STOP_HIGH;break;
    case STOP_HIGH:SCL(1);b->high_us=now;b->state=STOP_CHECK;break;
    case STOP_CHECK:
        if(!b->pins.get_scl(b->pins.ctx)&&now-b->high_us<100U)break;
        SDA(1);b->state=OFF;return 1;
    default:b->state=OFF;b->error=DW_BUS_ERROR;return 1;
    }
    return 0;
}
