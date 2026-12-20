#include "board.h"

/* Виртуальная LM3S6965EVB. UART0 модели PL011 Luminary уже подключён к chardev. */
#define MMIO32(address) (*(volatile uint32_t *)(uintptr_t)(address))
#define UART_REG(offset) MMIO32(0x4000c000u + (offset))
#define UART_DR   UART_REG(0x000u)
#define UART_FR   UART_REG(0x018u)
#define UART_IBRD UART_REG(0x024u)
#define UART_FBRD UART_REG(0x028u)
#define UART_LCRH UART_REG(0x02cu)
#define UART_CTL  UART_REG(0x030u)
#define UART_IM   UART_REG(0x038u)
#define UART_ICR  UART_REG(0x044u)
#define UART_IRQ 5u
#define IRQ_PRIORITY(n) (*(volatile uint8_t *)(uintptr_t)(0xe000e400u + (n)))
#define NVIC_ISER0 MMIO32(0xe000e100u)
#define NVIC_ICPR0 MMIO32(0xe000e280u)
#define RX_EMPTY (1u << 4)
#define TX_FULL (1u << 5)
#define RX_IRQ (1u << 4)

extern const uint8_t __flash_used[], __ram_used[];

uint32_t board_flash_used(void)
{
    return (uint32_t)(uintptr_t)__flash_used;
}

uint32_t board_ram_used(void)
{
    return (uint32_t)(uintptr_t)__ram_used;
}

void board_init(void)
{
    /* Дробный делитель UART = round(64 * f / (16 * 115200)). */
    const uint32_t divisor = (4u * BOARD_CLOCK_HZ + 57600u) / 115200u;
    UART_CTL = 0;
    UART_IM = 0;
    UART_IBRD = divisor / 64u;
    UART_FBRD = divisor % 64u;
    UART_LCRH = 3u << 5; /* 8N1 без FIFO, один байт команды вызывает RX IRQ. */
    UART_ICR = 0x7ffu;
    IRQ_PRIORITY(UART_IRQ) = 6u << 5; /* 3 бита NVIC, допускает ...FromISR. */
    NVIC_ICPR0 = 1u << UART_IRQ;
    NVIC_ISER0 = 1u << UART_IRQ;
    UART_IM = RX_IRQ;
    UART_CTL = (1u << 9) | (1u << 8) | 1u;
}

volatile uint32_t uart_rx_irqs;

void UART0_Handler(void)
{
    ++uart_rx_irqs;
    while ((UART_FR & RX_EMPTY) == 0u) {
        const uint32_t sample = UART_DR;
        if ((sample & 0xf00u) == 0u) {
            fw_rx_isr((uint8_t)sample);
        }
    }
    /* Чтение DR до опустошения снимает RX. Запись ICR здесь могла бы
       потерять прерывание для нового байта между последним FR и ICR. */
}

void board_write(const uint8_t *data, size_t length)
{
    for (size_t i = 0; i < length; ++i) {
        while ((UART_FR & TX_FULL) != 0u) {
            /* Только TX-задача взаимодействует с передатчиком. IRQ разрешены. */
        }
        UART_DR = data[i];
    }
}

void board_panic(void)
{
    __asm volatile ("cpsid i" ::: "memory");
    for (;;) {
        __asm volatile ("wfi");
    }
}

void board_idle(void)
{
    __asm volatile ("wfi");
}
