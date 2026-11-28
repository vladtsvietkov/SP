#include "dw_events.h"
#include "board.h"
#include <string.h>
static uint8_t transmit[24],receive[24];
static uint32_t current_ticket;
static uint8_t length,sent,received,active;
volatile uint32_t dw_spi_irq_count;
volatile uint32_t dw_spi_early_rx;
static void completion(unsigned error);
int dw_spi_begin(dw_sd_action const *a,uint32_t ticket) {
    if(active||!a->length||a->length>sizeof(transmit))return 0;
    SPI1->CR2&=~(SPI_CR2_TXEIE|SPI_CR2_RXNEIE|SPI_CR2_ERRIE);
    /* A receive byte without a matching transmitted byte belongs to the old
     * transaction. Drain at most the four-byte hardware FIFO, without waiting. */
    for(unsigned i=0;i<4;i++)if(SPI1->SR&SPI_SR_RXNE){
        (void)*(__IO uint8_t *)&SPI1->DR;dw_spi_early_rx++;
    }
    if(a->cs>=0)HAL_GPIO_WritePin(GPIOB,GPIO_PIN_0,a->cs?GPIO_PIN_SET:GPIO_PIN_RESET);
    current_ticket=ticket;length=a->length;memcpy(transmit,a->tx,length);
    sent=received=0;active=1;
    SPI1->CR2|=SPI_CR2_FRXTH;
    SPI1->CR1|=SPI_CR1_SPE;
    SPI1->CR2|=SPI_CR2_TXEIE|SPI_CR2_RXNEIE|SPI_CR2_ERRIE;
    return 1;
}
void dw_spi_cancel(void) {
    SPI1->CR2&=~(SPI_CR2_TXEIE|SPI_CR2_RXNEIE|SPI_CR2_ERRIE);
    SPI1->CR1&=~SPI_CR1_SPE;
    for(unsigned i=0;i<4;i++)if(SPI1->SR&SPI_SR_RXNE)(void)*(__IO uint8_t *)&SPI1->DR;
    HAL_NVIC_ClearPendingIRQ(SPI1_IRQn);
    active=0;
    HAL_GPIO_WritePin(GPIOB,GPIO_PIN_0,GPIO_PIN_SET);
}
static void completion(unsigned error) {
    BaseType_t wake=pdFALSE;SensorEvt *e;
    Q_NEW_X_FROM_ISR(e,SensorEvt,0,SPI_DONE_SIG);
    if(e){
        e->started_us=current_ticket;e->raw=length;e->error=(uint8_t)error;
        memcpy(e->bytes,receive,length);
        QACTIVE_POST_X_FROM_ISR(AO_Output,&e->super,0,&wake,0);
    }
    portYIELD_FROM_ISR(wake);
}
void SPI1_IRQHandler(void) {
    dw_spi_irq_count++;
    uint32_t flags=SPI1->SR;
    if(!active){SPI1->CR2&=~(SPI_CR2_TXEIE|SPI_CR2_RXNEIE|SPI_CR2_ERRIE);return;}
    if(flags&(SPI_SR_OVR|SPI_SR_MODF)){
        (void)*(__IO uint8_t *)&SPI1->DR;(void)SPI1->SR;
        SPI1->CR2&=~(SPI_CR2_TXEIE|SPI_CR2_RXNEIE|SPI_CR2_ERRIE);
        active=0;completion(1);return;
    }
    if(flags&SPI_SR_RXNE){
        uint8_t byte=*(__IO uint8_t *)&SPI1->DR;
        if(received<sent)receive[received++]=byte;
        else dw_spi_early_rx++;
        if(received==length&&sent==length){
            SPI1->CR2&=~(SPI_CR2_TXEIE|SPI_CR2_RXNEIE|SPI_CR2_ERRIE);
            active=0;completion(0);return;
        }
    }
    /* Keep at most one byte awaiting RX. The next TX slot is armed only
     * after the byte from the previous clock train has been consumed. */
    if(sent == received && sent < length){
        SPI1->CR2 |= SPI_CR2_TXEIE;
    }
    if((flags&SPI_SR_TXE)&&sent==received&&sent<length){
        *(__IO uint8_t *)&SPI1->DR=transmit[sent++];
        SPI1->CR2&=~SPI_CR2_TXEIE;
    }
}
void dw_write_marker(unsigned on) { GPIOA->BSRR=on?GPIO_PIN_7:(uint32_t)GPIO_PIN_7<<16; }
