#include "app_config.h"

#ifdef CONFIG_BOARD_XIANCHONG
#include "system/includes.h"
#include "app_main.h"
#include "tone_player.h"
#include "audio_config.h"
#include "../uart_v1.h"

static u8 asr_rx_dma[256] __attribute__((aligned(4)));
static volatile u32 asr_overflows;
static u16 asr_timer;
static u8 asr_wake_match_len;

static void asr_wake_word_match(const u8 *bytes, u32 count)
{
    static const u8 wake_frame[] = {
        0x7e, 0x06, 0xff, 0x06, 0x01, 0x01, 0x0d, 0xef
    };

    for (u32 i = 0; i < count; i++) {
        if (bytes[i] == wake_frame[asr_wake_match_len]) {
            asr_wake_match_len++;
        } else {
            asr_wake_match_len = (bytes[i] == wake_frame[0]) ? 1 : 0;
        }

        if (asr_wake_match_len == sizeof(wake_frame)) {
            puts("[ASR] wake word detected: \xE4\xBD\xA0\xE5\xA5\xBD\xE8\x8A\xAF\xE5\xAE\x9D\n");
            asr_wake_match_len = 0;
            if (tone_get_status()) {
                puts("[SPK] tone busy; test request ignored\n");
            } else if (app_var.goto_poweroff_flag) {
                puts("[SPK] power-off pending; test request ignored\n");
            } else {
                printf("[SPK] request 1kHz/5000ms, volume=%u/%u\n",
                       (unsigned)get_tone_vol(), (unsigned)get_max_sys_vol());
                printf("[SPK] tone request result=%d\n",
                       tone_play(TONE_XIANCHONG_SPEAKER_TEST, 1));
            }
        }
    }
}

static void asr_uart_irq(uart_dev port, enum uart_event_v1 event)
{
    if (event == UART_EVENT_RX_FIFO_OVF) {
        asr_overflows++;
    }
}

static void asr_uart_read(void *priv)
{
    static u32 reported_overflows;
    static const char hex[] = "0123456789ABCDEF";
    u8 bytes[32];
    char line[3 * sizeof(bytes)];
    u32 before_read = asr_overflows;
    int count = uart_recv_bytes(UART_NUM_2, bytes, sizeof(bytes));
    u32 overflows = asr_overflows;
    if (overflows != reported_overflows) {
        reported_overflows = overflows;
        asr_wake_match_len = 0;
        printf("[ASR] RX overflow: %u total, data lost\n", overflows);
    }

    if (count < 0) {
        printf("[ASR] RX stopped: %d\n", count);
        sys_timer_del(asr_timer);
        uart_deinit(UART_NUM_2);
        return;
    }
    if (!count) {
        return;
    }
    // An overflow resets the RX FIFO. A read spanning that reset is ambiguous.
    if (before_read == overflows) {
        asr_wake_word_match(bytes, count);
    }
    for (int i = 0; i < count; i++) {
        line[3 * i] = hex[bytes[i] >> 4];
        line[3 * i + 1] = hex[bytes[i] & 0xf];
        line[3 * i + 2] = ' ';
    }
    line[3 * count - 1] = '\0';
    printf("[ASR] RX %d: %s\n", count, line);
}

static int xianchong_asr_uart_init(void)
{
    const struct uart_config config = {
        .baud_rate = TCFG_ASR_UART_BAUDRATE,
        .tx_pin = NO_CONFIG_PORT,
        .rx_pin = TCFG_ASR_UART_RX_PORT,
        .parity = UART_PARITY_DISABLE,
    };
    const struct uart_dma_config dma = {
        .rx_timeout_thresh = 4000,  // Flush short bursts after 4 ms of idle.
        .frame_size = 32,
        .event_mask = UART_EVENT_RX_FIFO_OVF,
        .irq_callback = asr_uart_irq,
        .irq_priority = 1,
        .rx_cbuffer = asr_rx_dma,
        .rx_cbuffer_size = sizeof(asr_rx_dma),
    };
    int port = uart_init_new(UART_NUM_2, &config);
    if (port < 0) {
        printf("[ASR] UART2 open failed: %d\n", port);
        return port;
    }
    int err = uart_dma_init(port, &dma);
    if (err < 0) {
        printf("[ASR] RX DMA failed: %d\n", err);
        uart_deinit(port);
        return err;
    }
    asr_timer = sys_timer_add(NULL, asr_uart_read, 20);
    if (!asr_timer) {
        puts("[ASR] RX timer unavailable\n");
        uart_deinit(port);
        return -1;
    }
    printf("[ASR] UART2 RX ready: PA6 %u 8N1\n", (unsigned)config.baud_rate);
    return 0;
}

late_initcall(xianchong_asr_uart_init);
#endif
