/* Отдельное упражнение по GNU ld OVERLAY. В основную прошивку не линкуется. */
#include "board.h"

typedef uint32_t (*Operation)(const uint32_t *edges, uint32_t *pc);
typedef struct {
    const uint8_t *load;
    const uint8_t *length;  /* Абсолютный символ ld, используется только значение. */
    Operation run;
} Bank;

extern uint8_t __slot[];
extern const uint8_t __load_spread[], __load_bounce[], __size_spread[], __size_bounce[];

__attribute__((noinline, section(".bank_spread")))
static uint32_t spread(const uint32_t *edges, uint32_t *pc)
{
    __asm volatile ("mov %0, pc" : "=r"(*pc));
    uint32_t first = edges[0], last = edges[0];
    for (unsigned i = 1; i < 3; ++i) {
        if (edges[i] < first) first = edges[i];
        if (edges[i] > last) last = edges[i];
    }
    return last - first;
}

__attribute__((noinline, section(".bank_bounce")))
static uint32_t bounce(const uint32_t *edges, uint32_t *pc)
{
    __asm volatile ("mov %0, pc" : "=r"(*pc));
    return edges[4] - edges[2];
}

static const Bank banks[] = {
    {__load_spread, __size_spread, spread},
    {__load_bounce, __size_bounce, bounce}
};

/* Внешние прерывания замаскированы. Векторы требуются общему startup. */
void SVC_Handler(void) { board_panic(); }
void SysTick_Handler(void) { board_panic(); }
void PendSV_Handler(void) { board_panic(); }
void fw_rx_isr(uint8_t byte) { (void)byte; board_panic(); }

int main(void)
{
    __asm volatile ("cpsid i" ::: "memory");
    board_init();
    const uint8_t signature[4] = {'O', 'V', 'L', '4'};
    board_write(signature, sizeof(signature));

    /* Вектор O02. Первые три фронта A/B/C, затем два перехода C. */
    static const uint32_t edges[5] = {31200, 32100, 37600, 37950, 38300};
    for (unsigned i = 0; i < 3; ++i) {
        const Bank *bank = &banks[i % 2u];
        const size_t length = (uintptr_t)bank->length;
        /* Код загрузчика исполняется из Flash. Предыдущий вызов уже вернулся. */
        for (size_t j = 0; j < length; ++j) {
            __slot[j] = bank->load[j];
        }
        __asm volatile ("dsb\n\tisb" ::: "memory");

        uint32_t row[5] = {(uintptr_t)bank->run & ~1u, 0, (uintptr_t)bank->load, length, 0};
        row[4] = bank->run(edges, &row[1]);
        board_write((const uint8_t *)row, sizeof(row));
    }
    for (;;) board_idle();
}
