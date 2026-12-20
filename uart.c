// SPDX-FileCopyrightText: 2026 Anne Jan Brouwer
// SPDX-License-Identifier: MIT
#include "uart.h"
#include "ch32fun.h"
#include "apps/hhapp.h"

// PB17 and PB16, in GPIOB's CFGXR (pins 16 to 23, 4 bits each) and BSXR
#define PIN_TX 0
#define PIN_RX 1

#define FORMATS (HH_UART_8N2 | HH_UART_8E1 | HH_UART_8O1)  // the bits of the frame's format
#define ERRORS (USART_STATR_FE | USART_STATR_NE | USART_STATR_PE)

// What comes in: a ring of s_size bytes in the app's buffer, and after it
// one bit for each of them: an event (the byte is its number, negated)
static uint8_t* s_ring;  // NULL while closed
static uint16_t s_size;
static volatile uint16_t s_head, s_tail;
static bool s_lost;   // the ring was full: the next one that fits is HH_UART_LOST
static bool s_break;  // the last one was a break: a long break is one event

// What goes out
#define TX_SIZE 64  // power of two; holds TX_SIZE - 1
static uint8_t s_tx[TX_SIZE];
static volatile uint8_t s_tx_head, s_tx_tail;

static void pin_mode(unsigned pin, uint32_t mode) {
    GPIOB->CFGXR = (GPIOB->CFGXR & ~(0xFu << 4 * pin)) | mode << 4 * pin;
}

static bool put(uint8_t value, bool event) {
    unsigned at = s_head, next = at + 1 == s_size ? 0 : at + 1;
    if (next == s_tail) return false;
    uint8_t* bits = &s_ring[s_size + at / 8];
    uint8_t bit = (uint8_t)(1u << at % 8);
    s_ring[at] = value;
    *bits = event ? *bits | bit : *bits & ~bit;
    s_head = (uint16_t)next;
    return true;
}

static void push(int value) {  // a byte, or an event (< 0)
    if (s_lost) s_lost = !put(-HH_UART_LOST, true);
    if (s_lost || !put((uint8_t)(value < 0 ? -value : value), value < 0)) s_lost = true;
}

IRQ_HANDLER(USART3_IRQHandler) {
    uint32_t state = USART3->STATR;
    if (state & (USART_STATR_RXNE | USART_STATR_ORE | ERRORS)) {
        uint8_t data = (uint8_t)USART3->DATAR;  // after STATR: this clears the error flags
        bool is_break = state & USART_STATR_FE && !data;
        if (is_break) {
            if (!s_break) push(HH_UART_BREAK);
        } else if (state & ERRORS) {
            push(HH_UART_ERROR);
        } else if (state & USART_STATR_RXNE) {
            push(data);
        }
        s_break = is_break;
        if (state & USART_STATR_ORE) push(HH_UART_LOST);  // the byte in DATAR was good, those after it are gone
    }
    if (state & USART_STATR_TXE && USART3->CTLR1 & USART_CTLR1_TXEIE) {
        if (s_tx_tail == s_tx_head) {
            USART3->CTLR1 &= ~USART_CTLR1_TXEIE;
        } else {
            USART3->DATAR = s_tx[s_tx_tail];
            s_tx_tail = (s_tx_tail + 1) & (TX_SIZE - 1);
        }
    }
}

bool Uart_Open(uint32_t baud, uint8_t format, void* buffer, unsigned size) {
    Uart_Close();
    // USART3 runs from HCLK. These are the rates that BRR can hold at 48 MHz.
    if (baud < HH_UART_BAUD_MIN || baud > HH_UART_BAUD_MAX) return false;
    size = size > 0xFFFF ? 0xFFFF / 9 * 8 : size / 9 * 8;  // 8 bytes and their event bits
    if (!size) return false;
    s_ring = buffer;
    s_size = (uint16_t)size;
    s_head = s_tail = 0;
    s_lost = s_break = false;
    s_tx_head = s_tx_tail = 0;

    RCC->APB2PCENR |= RCC_AFIOEN | RCC_IOPBEN;
    RCC->APB1PCENR |= RCC_USART3EN;
    RCC->APB1PRSTR |= RCC_USART3RST;
    RCC->APB1PRSTR &= ~RCC_USART3RST;
    AFIO->PCFR1 |= AFIO_PCFR1_USART3_REMAP;  // 11: RX PB17, TX PB16
    USART3->BRR = (uint16_t)((FUNCONF_SYSTEM_CORE_CLOCK + baud / 2) / baud);
    uint8_t frame = format & FORMATS;
    if (frame == HH_UART_8N2) USART3->CTLR2 = USART_CTLR2_STOP_1;
    uint32_t control = USART_CTLR1_UE | USART_CTLR1_RE | USART_CTLR1_RXNEIE;
    if (frame & HH_UART_8E1) control |= USART_CTLR1_PCE | USART_CTLR1_M | (frame == HH_UART_8O1 ? USART_CTLR1_PS : 0);
    if (!(format & HH_UART_NO_TX)) control |= USART_CTLR1_TE;

    // RX pulled up: a header with nothing on it is a quiet line
    GPIOB->BSXR = 1u << PIN_RX;
    pin_mode(PIN_RX, GPIO_CFGLR_IN_PUPD);
    USART3->CTLR1 = (uint16_t)control;
    // The pin last: the USART holds the line high by now
    if (!(format & HH_UART_NO_TX))
        pin_mode(PIN_TX, format & HH_UART_OPEN_DRAIN ? GPIO_CFGLR_OUT_10Mhz_AF_OD : GPIO_CFGLR_OUT_10Mhz_AF_PP);
    NVIC_EnableIRQ(USART3_IRQn);
    return true;
}

void Uart_Pause(void) {
    if (!s_ring) return;
    NVIC_DisableIRQ(USART3_IRQn);
    while (!(USART3->STATR & USART_STATR_TC)) {}  // at most two bytes
}

void Uart_Resume(void) {
    if (!s_ring) return;
    push(HH_UART_LOST);
    NVIC_EnableIRQ(USART3_IRQn);
}

void Uart_Close(void) {
    if (!s_ring) return;
    Uart_Pause();
    s_ring = NULL;
    pin_mode(PIN_TX, GPIO_CFGLR_IN_FLOAT);
    pin_mode(PIN_RX, GPIO_CFGLR_IN_FLOAT);
    USART3->CTLR1 = 0;
    RCC->APB1PCENR &= ~RCC_USART3EN;
}

int Uart_Read(uint8_t* data, unsigned max) {
    if (!s_ring) return 0;
    unsigned n = 0;
    while (n < max && s_tail != s_head) {
        unsigned at = s_tail;
        bool event = s_ring[s_size + at / 8] >> at % 8 & 1;
        if (event && n) break;  // the bytes before it first
        uint8_t value = s_ring[at];
        s_tail = (uint16_t)(at + 1 == s_size ? 0 : at + 1);
        if (event) return -value;
        data[n++] = value;
    }
    return (int)n;
}

unsigned Uart_Write(const void* data, unsigned length) {
    if (!s_ring || !(USART3->CTLR1 & USART_CTLR1_TE)) return 0;
    const uint8_t* bytes = data;
    unsigned n = 0;
    while (n < length) {
        uint8_t next = (s_tx_head + 1) & (TX_SIZE - 1);
        if (next == s_tx_tail) break;
        s_tx[s_tx_head] = bytes[n++];
        s_tx_head = next;
    }
    if (n) USART3->CTLR1 |= USART_CTLR1_TXEIE;
    return n;
}
