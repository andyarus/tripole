#ifndef TRIPOLE_BOARD_H
#define TRIPOLE_BOARD_H

#include <stddef.h>
#include <stdint.h>

/* QEMU stellaris: RCC.SYSDIV = 15 after reset, 200 MHz / 16. */
#define BOARD_CLOCK_HZ 12500000u

void board_init(void);
void board_idle(void);
void board_write(const uint8_t *data, size_t length);
uint32_t board_flash_used(void);
uint32_t board_ram_used(void);
void board_panic(void) __attribute__((noreturn));

extern volatile uint32_t uart_rx_irqs;
void UART0_Handler(void);
void fw_rx_isr(uint8_t byte); /* Реализует приложение. Вызывается в контексте IRQ5. */

#endif
