#include "app_config.h"

#ifdef CONFIG_BOARD_CHENGCHONG
#include "system/includes.h"
#include "asm/gpio.h"
#include "asm/spi.h"
#include "asm/timer.h"
#include "chengchong_lcd.h"

#if TCFG_CC_LCD_ENABLE

enum { WIDTH = 240, HEIGHT = 296, ROWS_PER_TICK = 4, DRAW_PERIOD_MS = 10 };
/* Use the controller setting from the photographed V1.1 bring-up build. */
enum { PANEL_MADCTL = 0x00 };
enum lcd_phase { RELEASE_RESET, WAKE_PANEL, CONFIGURE_PANEL, DISPLAY_ON, DRAW };
enum lcd_frame { RED, GREEN, BLUE, CHART };

/* Panel-specific values from the 240 x 296 single-data-line JD9853 example.
 * DE selects the register page. D7 on page 0 selects the serial data mode. */
static const struct {
    u8 cmd;
    u8 count;
    u8 data[32];
} panel_init[] = {
    {0xdf, 2, {0x98, 0x53}},
    {0xde, 1, {0x00}},
    {0xb2, 1, {0x25}},
    {0xb7, 4, {0x00, 0x21, 0x00, 0x49}},
    {0xbb, 6, {0x4f, 0x1a, 0x55, 0x73, 0x6f, 0xf0}},
    {0xc0, 2, {0x44, 0xa4}},
    {0xc1, 1, {0x12}},
    {0xc3, 8, {0x7d, 0x07, 0x14, 0x06, 0xc8, 0x71, 0x6c, 0x77}},
    {0xc4, 12, {0x00, 0x00, 0x94, 0x79, 0x25, 0x0a, 0x16, 0x79, 0x25, 0x0a, 0x16, 0x82}},
    {0xc8, 32, {0x3f, 0x34, 0x2b, 0x20, 0x2a, 0x2c, 0x24, 0x24,
                0x21, 0x22, 0x20, 0x15, 0x10, 0x0b, 0x06, 0x00,
                0x3f, 0x34, 0x2b, 0x20, 0x2a, 0x2c, 0x24, 0x24,
                0x21, 0x22, 0x20, 0x15, 0x10, 0x0b, 0x06, 0x00}},
    {0xd0, 5, {0x04, 0x06, 0x6b, 0x0f, 0x00}},
    {0xd7, 2, {0x00, 0x30}},
    {0xe6, 1, {0x14}},
    {0xde, 1, {0x01}},
    {0xb7, 5, {0x03, 0x13, 0xef, 0x35, 0x35}},
    {0xc1, 3, {0x14, 0x15, 0xc0}},
    {0xc2, 2, {0x06, 0x3a}},
    {0xc4, 2, {0x72, 0x12}},
    {0xbe, 1, {0x00}},
    {0xde, 1, {0x00}},
    {0x35, 1, {0x00}},             /* TE output; this test does not wait for TE */
    {0x36, 1, {PANEL_MADCTL}},
    {0x3a, 1, {0x05}},             /* RGB565 */
};

static const u16 colors[] = {0xf800, 0x07e0, 0x001f};
static const char *const frame_names[] = {"RED", "GREEN", "BLUE", "CHART"};
static u8 line[WIDTH * 2] __attribute__((aligned(4)));
static enum lcd_phase phase;
static enum lcd_frame frame;
static u16 next_row;
static u16 timer_id;
static u8 spi_is_open;
static u32 wait_start_ms;
static u16 wait_ms;

/* The caller holds CS low through the command and all of its data. */
static int send_command(u8 cmd, const u8 *data, unsigned count)
{
    gpio_set_output_value(TCFG_CC_LCD_DC, 0);
    int err = spi_send_byte(SPI1, cmd);
    gpio_set_output_value(TCFG_CC_LCD_DC, 1);
    for (unsigned i = 0; !err && i < count; ++i) {
        err = spi_send_byte(SPI1, data[i]);
    }
    return err;
}

static int set_window(u16 first_y, u16 last_y)
{
    static const u8 columns[] = {0, 0, (WIDTH - 1) >> 8, (WIDTH - 1) & 0xff};
    const u8 rows[] = {first_y >> 8, first_y & 0xff, last_y >> 8, last_y & 0xff};
    int err = send_command(0x2a, columns, sizeof(columns));
    return err ? err : send_command(0x2b, rows, sizeof(rows));
}

static int configure_panel(void)
{
    for (unsigned i = 0; i < ARRAY_SIZE(panel_init); ++i) {
        int err = send_command(panel_init[i].cmd, panel_init[i].data, panel_init[i].count);
        if (err) {
            return err;
        }
    }
    int err = set_window(0, HEIGHT - 1);
    return err ? err : send_command(0x11, NULL, 0);
}

static void make_line(u16 y)
{
    for (unsigned x = 0; x < WIDTH; ++x) {
        u16 pixel;
        if (frame != CHART) {
            pixel = colors[frame];
        } else if (x < 2 || x >= WIDTH - 2 || y < 2 || y >= HEIGHT - 2) {
            pixel = 0xffff;       /* two-pixel outline */
        } else if (x >= 18 && x < 44 && y >= 18 && y < 50 && (x < 24 || y >= 44)) {
            pixel = 0xffff;       /* upright L in the top left */
        } else if (y >= HEIGHT / 2 - 6 && y < HEIGHT / 2 + 6 &&
                   ((x >= 100 && x < 112) || (x >= 128 && x < 140))) {
            pixel = 0x0000;       /* two revision marks in the green band */
        } else {
            pixel = colors[x / (WIDTH / 3)];
        }
        line[2 * x] = pixel >> 8;
        line[2 * x + 1] = pixel & 0xff;
    }
}

static unsigned line_word(unsigned x)
{
    return ((unsigned)line[2 * x] << 8) | line[2 * x + 1];
}

static int draw_rows(void)
{
    u16 end = next_row + ROWS_PER_TICK;
    if (end > HEIGHT) {
        end = HEIGHT;
    }
    int err = set_window(next_row, end - 1);
    if (!err) {
        err = send_command(0x2c, NULL, 0);
    }
    for (; !err && next_row < end; ++next_row) {
        make_line(next_row);
        int sent = spi_dma_send(SPI1, line, sizeof(line));
        if (sent != sizeof(line)) {
            return sent < 0 ? sent : -1;
        }
        /* Sample the actual DMA buffer once per frame, across the L stem. */
        if (next_row == 30) {
            printf("[LCD] %s row30 x20/120/219=%04x/%04x/%04x\n", frame_names[frame],
                   line_word(20), line_word(120), line_word(219));
        }
    }
    return err;
}

static void release_bus(void)
{
    if (timer_id) {
        sys_timer_del(timer_id);
        timer_id = 0;
    }
    if (spi_is_open) {
        spi_close(SPI1);
        spi_is_open = 0;
    }
}

void chengchong_lcd_stop(void)
{
    release_bus();
    gpio_direction_output(TCFG_CC_LCD_BACKLIGHT, 0);
    gpio_direction_output(TCFG_CC_LCD_RESET, 0);
}

static void lcd_tick(void *priv)
{
    u16 delay = DRAW_PERIOD_MS;
    int err = 0;
    /* A periodic callback may already be queued. Measure from the last
     * completed operation, including across the millisecond counter wrap. */
    if (!timer_id || (u32)(timer_get_ms() - wait_start_ms) < wait_ms) {
        return;
    }
    if (phase != RELEASE_RESET) {
        gpio_set_output_value(TCFG_CC_LCD_CS, 0);
    }
    switch (phase) {
    case RELEASE_RESET:
        gpio_set_output_value(TCFG_CC_LCD_RESET, 1);
        phase = WAKE_PANEL;
        delay = 120;
        break;
    case WAKE_PANEL:
        err = send_command(0x11, NULL, 0);
        phase = CONFIGURE_PANEL;
        delay = 120;
        break;
    case CONFIGURE_PANEL:
        err = configure_panel();
        phase = DISPLAY_ON;
        delay = 120;
        break;
    case DISPLAY_ON:
        err = send_command(0x29, NULL, 0);
        phase = DRAW;
        delay = 20;
        break;
    case DRAW:
        err = draw_rows();
        break;
    }
    gpio_set_output_value(TCFG_CC_LCD_CS, 1);
    if (err) {
        printf("[LCD] SPI error %d at row %u\n", err, next_row);
        chengchong_lcd_stop();
        return;
    }
    if (next_row == HEIGHT) {
        printf("[LCD] frame sent: %s\n", frame_names[frame]);
        if (frame == RED) {
            gpio_set_output_value(TCFG_CC_LCD_BACKLIGHT, 1);
        }
        if (frame == CHART) {
            release_bus();        /* panel RAM keeps the last image */
            return;
        }
        ++frame;
        next_row = 0;
        delay = 1500;
    }
    wait_start_ms = timer_get_ms();
    wait_ms = delay;
}

void chengchong_lcd_start(void)
{
    if (timer_id) {
        return;
    }
    gpio_direction_output(TCFG_CC_LCD_BACKLIGHT, 0);
    gpio_direction_output(TCFG_CC_LCD_CS, 1);
    gpio_direction_output(TCFG_CC_LCD_DC, 1);
    gpio_direction_output(TCFG_CC_LCD_RESET, 0);
    if (spi_open(SPI1)) {
        puts("[LCD] SPI1 open failed\n");
        return;
    }
    spi_is_open = 1;
    phase = RELEASE_RESET;
    frame = RED;
    next_row = 0;
    wait_start_ms = timer_get_ms();
    wait_ms = 50;
    timer_id = sys_timer_add(NULL, lcd_tick, DRAW_PERIOD_MS);
    if (!timer_id) {
        puts("[LCD] timer allocation failed\n");
        chengchong_lcd_stop();
        return;
    }
    printf("[LCD] JD9853 240x296 SPI1 4MHz MADCTL=0x%02x pixel-map=direct-rgb565\n",
           (unsigned)PANEL_MADCTL);
}
#else
/* Keep the existing application calls valid without touching LCD reset/PG3. */
void chengchong_lcd_start(void)
{
    gpio_direction_output(TCFG_CC_LCD_BACKLIGHT, 0);
    puts("[LCD] disabled for GPS UART2 test; PG3 released\n");
}

void chengchong_lcd_stop(void)
{
    gpio_direction_output(TCFG_CC_LCD_BACKLIGHT, 0);
}
#endif // TCFG_CC_LCD_ENABLE
#endif // CONFIG_BOARD_CHENGCHONG
