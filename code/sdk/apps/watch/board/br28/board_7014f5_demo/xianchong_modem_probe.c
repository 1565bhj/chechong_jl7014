#include "app_config.h"

#ifdef CONFIG_BOARD_XIANCHONG
#include "system/includes.h"
#include "asm/power/p11.h"
#include "../uart_v1.h"

// U3 main UART0 is on the 1.8 V side of Q1/Q8. JL UART0 and UART2
// are already used by the log and the wake-word chip respectively.
enum { SYNC, MODEL, REVISION, DONE };
static const char *const commands[] = { "AT", "AT+CGMM", "AT+CGMR" };
static u8 modem_rx_dma[1024] __attribute__((aligned(4)));
static u8 modem_tx[16] __attribute__((aligned(4)));
static volatile u8 rx_overflow;
static u32 rx_bytes;
static u8 rx_prefix[48];
static u16 probe_timer;
static u32 last_send;
static u8 step, attempts, waiting, got_identity;
static char line[160];
static unsigned used;
static u8 drop_line;
static u8 pb4_intervals;

static void modem_irq(uart_dev port, enum uart_event_v1 event)
{
    if (event == UART_EVENT_RX_FIFO_OVF) {
        rx_overflow = 1;
    }
}

static void finish_probe(const char *reason)
{
    sys_timer_del(probe_timer);
    uart_deinit(UART_NUM_1);
    unsigned saved = MIN(rx_bytes, sizeof(rx_prefix));
    printf("[4G] RX bytes=%u first=%u\n", (unsigned)rx_bytes, saved);
    for (unsigned offset = 0; offset < saved; offset += 16) {
        static const char hex[] = "0123456789ABCDEF";
        char row[3 * 16];
        unsigned count = MIN(16u, saved - offset);
        for (unsigned i = 0; i < count; i++) {
            u8 value = rx_prefix[offset + i];
            row[3 * i] = hex[value >> 4];
            row[3 * i + 1] = hex[value & 0x0f];
            row[3 * i + 2] = ' ';
        }
        row[3 * count - 1] = '\0';
        printf("[4G] RX hex %s\n", row);
    }
    if (reason) {
        printf("[4G] FAIL cmd=%s reason=%s\n", commands[step], reason);
    } else {
        puts("[4G] PASS AT model revision\n");
    }
}

// The UART has released PB4. Sample the pad at the end of each one-second hold.
static void pb4_scope_tick(void *priv)
{
    unsigned drive = pb4_intervals & 1;
    unsigned pad = !!(JL_PORTB->IN & BIT(4));
    unsigned out = !!(JL_PORTB->OUT & BIT(4));
    unsigned dir = !!(JL_PORTB->DIR & BIT(4));
    unsigned die = !!(JL_PORTB->DIE & BIT(4));
    unsigned omap = JL_OMAP->PB4_OUT & 3;
    unsigned p11 = !!(P11_PORT->PB_SEL & BIT(4));
    printf("[4G] PB4 drive=%u pad=%u out=%u dir=%u die=%u omap=%u p11=%u\n",
           drive, pad, out, dir, die, omap, p11);
    if (++pb4_intervals == 10) {
        gpio_set_direction(IO_PORTB_04, 1);
        gpio_set_die(IO_PORTB_04, 0);
        sys_timer_del(probe_timer);
        puts("[4G] PB4 END released\n");
        return;
    }
    gpio_set_output_value(IO_PORTB_04, !drive);
}

static void start_pb4_scope(void)
{
    probe_timer = sys_timer_add(NULL, pb4_scope_tick, 1000);
    if (!probe_timer) {
        puts("[4G] PB4 skipped: no timer\n");
        return;
    }
    pb4_intervals = 0;
    gpio_direction_output(IO_PORTB_04, 0);
    gpio_set_die(IO_PORTB_04, 1);
    puts("[4G] PB4 BEGIN low/high 1000ms x5\n");
}

// Commands are issued one at a time. Echo and unsolicited indications can
// arrive between payload and OK. Both identity replies include digits.
static const char *accept_line(void)
{
    if (!waiting || !strcmp(line, commands[step])) {
        return NULL;
    }
    if (!strcmp(line, "ERROR") || !strncmp(line, "+CME ERROR", 10)) {
        printf("[4G] RX %s\n", line);
        return "modem_error";
    }
    if (!strcmp(line, "OK")) {
        if (step != SYNC && !got_identity) {
            return "missing_identity";
        }
        printf("[4G] RX OK cmd=%s\n", commands[step]);
        step++;
        attempts = waiting = got_identity = 0;
    } else if (step != SYNC && line[0] != '+' && line[0] != '^') {
        for (unsigned i = 0; line[i]; i++) {
            if (line[i] >= '0' && line[i] <= '9') {
                printf("[4G] %s=%s\n", step == MODEL ? "model" : "revision", line);
                got_identity = 1;
                break;
            }
        }
    }
    return NULL;
}

static void modem_tick(void *priv)
{
    u8 bytes[128];
    int n = uart_recv_bytes(UART_NUM_1, bytes, sizeof(bytes));
    if (n < 0 || rx_overflow) {
        finish_probe(n < 0 ? "rx_error" : "rx_overflow");
        return;
    }
    // Count bytes delivered by UART1 before text framing, including binary and echo.
    if (n > 0) {
        if (rx_bytes < sizeof(rx_prefix)) {
            unsigned keep = MIN((unsigned)n, sizeof(rx_prefix) - rx_bytes);
            memcpy(rx_prefix + rx_bytes, bytes, keep);
        }
        rx_bytes += (unsigned)n;
    }
    for (int i = 0; i < n; i++) {
        u8 c = bytes[i];
        if (c == '\r' || c == '\n') {
            if (used && !drop_line) {
                line[used] = 0;
                const char *err = accept_line();
                if (err || step == DONE) {
                    finish_probe(err);
                    return;
                }
            }
            used = drop_line = 0;
        } else if (c < 32 || c > 126 || used >= sizeof(line) - 1) {
            drop_line = 1;
        } else if (!drop_line) {
            line[used++] = c;
        }
    }
    u32 now = timer_get_ms();
    if (waiting && now - last_send < (step == SYNC ? 1000u : 3000u)) {
        return;
    }
    if (waiting && (step != SYNC || attempts >= 30)) {
        finish_probe("timeout");
        if (step == SYNC && rx_bytes == 0) {
            start_pb4_scope();
        }
        return;
    }
    unsigned len = strlen(commands[step]);
    memcpy(modem_tx, commands[step], len);
    modem_tx[len++] = '\r';
    if (uart_is_send_complete(UART_NUM_1) != 1 ||
        uart_send_bytes(UART_NUM_1, modem_tx, len) != len) {
        finish_probe("tx_error");
        return;
    }
    attempts++;
    printf("[4G] TX %s try=%u\n", commands[step], (unsigned)attempts);
    waiting = 1;
    last_send = now;
}

static int modem_probe_init(void)
{
    const struct uart_config cfg = {
        .baud_rate = 115200, .tx_pin = IO_PORTB_04, .rx_pin = IO_PORTB_05,
        .parity = UART_PARITY_DISABLE,
    };
    const struct uart_dma_config dma = {
        .rx_timeout_thresh = 4000, .frame_size = 64,
        .event_mask = UART_EVENT_RX_FIFO_OVF, .irq_callback = modem_irq,
        .irq_priority = 1, .rx_cbuffer = modem_rx_dma, .rx_cbuffer_size = sizeof(modem_rx_dma),
    };
    int port = uart_init_new(UART_NUM_1, &cfg);
    if (port < 0) {
        printf("[4G] FAIL uart1_open=%d\n", port);
        return port;
    }
    int err = uart_dma_init(port, &dma);
    if (err < 0) {
        printf("[4G] FAIL uart1_dma=%d\n", err);
        uart_deinit(port);
        return err;
    }
    // UART1 is ready with TX idle high. Switch only the two modem pads to MSYS.
    const u32 modem_pins = BIT(4) | BIT(5);
    u32 before = P11_PORT->PB_SEL;
    P11_PORT->PB_SEL &= ~modem_pins;
    u32 after = P11_PORT->PB_SEL;
    printf("[4G] P11 select PB4=%u->%u PB5=%u->%u\n",
           (unsigned)!!(before & BIT(4)), (unsigned)!!(after & BIT(4)),
           (unsigned)!!(before & BIT(5)), (unsigned)!!(after & BIT(5)));
    if (after & modem_pins) {
        uart_deinit(port);
        puts("[4G] FAIL modem pins still owned by P11\n");
        return -1;
    }
    // R35 holds U3 PWR_ON/OFF low. PC1 switches VBAT_LTE; PG0 holds DTR awake.
    gpio_direction_output(IO_PORTG_00, 0);
    gpio_direction_output(IO_PORTC_01, 1);
    probe_timer = sys_timer_add(NULL, modem_tick, 20);
    if (!probe_timer) {
        gpio_direction_output(IO_PORTC_01, 0);
        uart_deinit(port);
        puts("[4G] FAIL no_timer\n");
        return -1;
    }
    puts("[4G] BEGIN PC1=on UART1 TX=PB4 RX=PB5 115200 8N1\n");
    return 0;
}

late_initcall(modem_probe_init);
#endif
