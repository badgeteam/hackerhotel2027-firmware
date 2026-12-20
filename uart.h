// SPDX-FileCopyrightText: 2026 Anne Jan Brouwer
// SPDX-License-Identifier: MIT
#pragma once
// The UART on header J3: USART3, RX on PB17 (pin 1), TX on PB16 (pin 2).
// Apps use it through the app API (uart_* in apps/hhapp.h, which explains
// the formats and the events). While nobody has it open, both pins are
// inputs and the USART has no clock.
#include <stdbool.h>
#include <stdint.h>

// Receives into buffer, which stays in use until Uart_Close(). False for a
// baud rate out of range or a buffer that is too small.
bool Uart_Open(uint32_t baud, uint8_t format, void* buffer, unsigned size);

// Drops what has not started to go out, waits for the byte that has.
void Uart_Close(void);

int Uart_Read(uint8_t* data, unsigned max);
unsigned Uart_Write(const void* data, unsigned length);

// For standby: no interrupt (it would wake the badge), and no byte halfway
// out (it would hold the line low). What came in meanwhile is lost: the
// app reads HH_UART_LOST. Both do nothing while the UART is closed.
void Uart_Pause(void);
void Uart_Resume(void);
