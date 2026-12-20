#include "board.h"

/* Символы скрипта компоновки. Адреса и границы секций кратны 4. */
extern uint32_t __initial_msp[], __data_load[], __data_start[], __data_end[];
extern uint32_t __bss_start[], __bss_end[];

int main(void);
void SVC_Handler(void);
void PendSV_Handler(void);
void SysTick_Handler(void);

void Reset_Handler(void)
{
    const uint32_t *src = __data_load;
    for (uint32_t *p = __data_start; p < __data_end; ++p) {
        *p = *src++;
    }
    for (uint32_t *p = __bss_start; p < __bss_end; ++p) {
        *p = 0;
    }
    (void)main();
    board_panic();
}

/* Для анализа в GDB после необработанного исключения: p/x board_fault. */
volatile struct {
    uint32_t ipsr;
    uint32_t cfsr;
    uint32_t hfsr;
} board_fault;

static void unexpected(void)
{
    __asm volatile ("mrs %0, ipsr" : "=r"(board_fault.ipsr));
    board_fault.cfsr = *(volatile uint32_t *)0xe000ed28u;
    board_fault.hfsr = *(volatile uint32_t *)0xe000ed2cu;
    board_panic();
}

/* Все 64 внешних IRQ модели имеют безопасный обработчик. */
#define STOP ((uintptr_t)unexpected)
#define STOP8 STOP, STOP, STOP, STOP, STOP, STOP, STOP, STOP
__attribute__((section(".isr_vector"), used))
const uintptr_t vectors[] = {
    (uintptr_t)__initial_msp, (uintptr_t)Reset_Handler,
    STOP, STOP, STOP, STOP, STOP, 0, 0, 0, 0,
    (uintptr_t)SVC_Handler, STOP, 0, (uintptr_t)PendSV_Handler, (uintptr_t)SysTick_Handler,
    STOP, STOP, STOP, STOP, STOP, (uintptr_t)UART0_Handler, STOP, STOP,
    STOP8, STOP8, STOP8, STOP8, STOP8, STOP8, STOP8
};
_Static_assert(sizeof vectors == (16 + 64) * 4, "LM3S vector count");
