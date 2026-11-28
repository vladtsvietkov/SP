#include "sd_async.h"
#include <string.h>
enum { BEGIN,INIT_CLOCKS,CMD_SELECT,CMD_SEND,CMD_SENT,CMD_RESPONSE,ECHO,OCR,
       READ_TOKEN,READ_DATA,READ_CRC,WRITE_READY,WRITE_TOKEN,WRITE_DATA,
       WRITE_CRC,WRITE_RESPONSE,WRITE_BUSY,FINISH,DONE };
static void clocks(dw_sd_action *a,unsigned n,int cs) {
    memset(a->tx,255,sizeof(a->tx));a->length=(uint8_t)n;a->cs=(int8_t)cs;a->delay_ms=0;
}
static int command(dw_sd_async *d,dw_sd_action *a,uint8_t c,uint32_t arg) {
    d->command=c;d->argument=arg;d->tries=0;d->state=CMD_SELECT;clocks(a,1,1);return 1;
}
static int finish(dw_sd_async *d,dw_sd_action *a,unsigned error) {
    d->error=(uint8_t)error;d->state=FINISH;clocks(a,1,1);return 1;
}
void dw_sd_begin(dw_sd_async *d,unsigned operation,uint32_t sector,uint8_t *block,uint32_t now) {
    d->state=BEGIN;d->operation=(uint8_t)operation;d->sector=sector;d->block=block;
    d->began=d->wait_since=now;d->error=d->success=0;d->offset=0;
}
int dw_sd_advance(dw_sd_async *d,uint32_t now,uint8_t const *rx,unsigned n,dw_sd_action *a) {
    unsigned count;
    if(d->state==DONE)return 0;
    if(now-d->began>2000U&&d->state!=FINISH)return finish(d,a,1);
    switch(d->state) {
    case BEGIN:
        if(d->operation==DW_SD_INIT){d->state=INIT_CLOCKS;clocks(a,10,1);return 1;}
        return command(d,a,d->operation==DW_SD_READ?17:24,d->high_capacity?d->sector:d->sector*512U);
    case INIT_CLOCKS:return command(d,a,0,0);
    case CMD_SELECT:clocks(a,1,0);d->state=CMD_SEND;return 1;
    case CMD_SEND:
        clocks(a,6,-1);a->tx[0]=(uint8_t)(64U|d->command);
        for(unsigned i=0;i<4;i++)a->tx[i+1]=(uint8_t)(d->argument>>(24U-8U*i));
        a->tx[5]=d->command==0?0x95:d->command==8?0x87:1;d->state=CMD_SENT;return 1;
    case CMD_SENT:clocks(a,1,-1);d->state=CMD_RESPONSE;return 1;
    case CMD_RESPONSE:
        if(n!=1)return finish(d,a,2);
        d->response=rx[0];
        if(rx[0]&128U){if(++d->tries>=16)return finish(d,a,3);clocks(a,1,-1);return 1;}
        switch(d->command) {
        case 0:if(rx[0]!=1)return finish(d,a,4);return command(d,a,8,0x1aa);
        case 8:if(rx[0]!=1)return finish(d,a,5);d->state=ECHO;clocks(a,4,-1);return 1;
        case 55:if(rx[0]>1)return finish(d,a,6);return command(d,a,41,0x40000000);
        case 41:
            if(rx[0]==1&&now-d->began<1000U){int r=command(d,a,55,0);a->delay_ms=1;return r;}
            if(rx[0])return finish(d,a,7);
            return command(d,a,58,0);
        case 58:if(rx[0])return finish(d,a,8);d->state=OCR;clocks(a,4,-1);return 1;
        case 16:return finish(d,a,rx[0]?9:0);
        case 17:
            if(rx[0])return finish(d,a,10);
            d->wait_since=now;d->state=READ_TOKEN;clocks(a,1,-1);return 1;
        case 24:
            if(rx[0])return finish(d,a,11);
            d->wait_since=now;d->state=WRITE_READY;clocks(a,1,-1);return 1;
        default:return finish(d,a,12);
        }
    case ECHO:
        if(n!=4||rx[0]||rx[1]||rx[2]!=1||rx[3]!=0xaa)return finish(d,a,13);
        return command(d,a,55,0);
    case OCR:
        if(n!=4)return finish(d,a,14);
        d->high_capacity=!!(rx[0]&64U);
        return d->high_capacity?finish(d,a,0):command(d,a,16,512);
    case READ_TOKEN:
        if(n!=1)return finish(d,a,15);
        if(rx[0]==255&&now-d->wait_since<200U){clocks(a,1,-1);a->delay_ms=1;return 1;}
        if(rx[0]!=254)return finish(d,a,16);
        d->offset=0;d->state=READ_DATA;clocks(a,24,-1);return 1;
    case READ_DATA:
        if(!n||d->offset+n>512)return finish(d,a,17);
        memcpy(d->block+d->offset,rx,n);d->offset+=(uint16_t)n;
        if(d->offset==512){d->state=READ_CRC;clocks(a,2,-1);return 1;}
        count=512U-d->offset;clocks(a,count>24?24:count,-1);return 1;
    case READ_CRC:return finish(d,a,0);
    case WRITE_READY:
        if(n!=1)return finish(d,a,18);
        if(rx[0]!=255){if(now-d->wait_since>=200U)return finish(d,a,19);clocks(a,1,-1);a->delay_ms=1;return 1;}
        clocks(a,1,-1);a->tx[0]=254;d->state=WRITE_TOKEN;d->offset=0;return 1;
    case WRITE_TOKEN:case WRITE_DATA:
        if(d->offset==512){clocks(a,2,-1);d->state=WRITE_CRC;return 1;}
        count=512U-d->offset;if(count>24)count=24;
        clocks(a,count,-1);memcpy(a->tx,d->block+d->offset,count);d->offset+=(uint16_t)count;
        d->state=WRITE_DATA;return 1;
    case WRITE_CRC:clocks(a,1,-1);d->state=WRITE_RESPONSE;return 1;
    case WRITE_RESPONSE:
        if(n!=1||(rx[0]&31U)!=5U)return finish(d,a,20);
        d->wait_since=now;d->state=WRITE_BUSY;clocks(a,1,-1);return 1;
    case WRITE_BUSY:
        if(n!=1)return finish(d,a,21);
        if(rx[0]==255)return finish(d,a,0);
        if(now-d->wait_since>=500U)return finish(d,a,22);
        clocks(a,1,-1);a->delay_ms=1;return 1;
    case FINISH:d->success=!d->error;d->state=DONE;return 0;
    default:return finish(d,a,23);
    }
}
