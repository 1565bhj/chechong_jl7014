#include "app_config.h"

#ifdef CONFIG_BOARD_XIANCHONG
#include "system/includes.h"
#include "asm/power/p11.h"
#include "../uart_v1.h"

// U3 main UART0 is on the 1.8 V side of Q1/Q8. JL UART0 and UART2
// are already used by the log and the wake-word chip respectively.
enum {
    SYNC, MODEL, REVISION, SIM_QUERY, REG_QUERY, SIGNAL_QUERY,
    ATTACH_QUERY, CONTEXT_QUERY, ACTIVE_QUERY, ADDRESS_QUERY, DNS_QUERY, DONE
};
static const char *const commands[] = {
    "AT", "AT+CGMM", "AT+CGMR", "AT+CPIN?", "AT+CEREG?", "AT+CSQ",
    "AT+CGATT?", "AT+CGDCONT?", "AT+CGACT?", "AT+CGPADDR",
    "AT+MDNSGIP=\"joyinside.com\",1"
};
enum { SIM_TRIES = 10, SIM_INTERVAL_MS = 2000, REG_TRIES = 25, REG_INTERVAL_MS = 5000 };
enum { DNS_TIMEOUT_MS = 130000 };
enum { SIM_UNAVAILABLE, SIM_READY, SIM_INITIALIZING };
static u8 modem_rx_dma[1024] __attribute__((aligned(4)));
static u8 modem_rx_chunk[128];
static u8 modem_tx[64] __attribute__((aligned(4)));
static volatile u8 rx_overflow;
static u32 rx_bytes;
static u8 rx_prefix[48];
static u16 probe_timer;
static u32 last_send;
static u8 step, attempts, waiting, got_payload;
static u8 sim_state, reg_status;
static u8 attach_state = 0xff;
static u8 active_contexts[32];
static u8 active_lines, active_context_count, address_lines, config_lines;
static u8 active_context_has_address, cid1_has_address;
static u8 dns_command_ok, dns_result;
static char pdp_ip1[48], pdp_ip2[48];
static char dns_domain[256], dns_ip[48];
static char line[256];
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
        printf("[4G] FAIL cmd=%s reason=%s\n",
               step == DONE ? "AT+MDNSGIP" : commands[step], reason);
    } else {
        puts("[4G] PASS DNS joyinside.com\n");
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

static const char *skip_spaces(const char *p)
{
    while (*p == ' ') {
        p++;
    }
    return p;
}

// AT+CSQ and AT+CEREG? both start with two decimal fields. Registration
// URCs have no mode field: their second field, if present, is a quoted TAC.
static int read_field(const char **cursor)
{
    const char *p = skip_spaces(*cursor);
    if (*p < '0' || *p > '9') {
        return -1;
    }
    unsigned value = 0;
    do {
        value = value * 10 + (*p++ - '0');
        if (value > 255) {
            return -1;
        }
    } while (*p >= '0' && *p <= '9');
    *cursor = skip_spaces(p);
    return value;
}

static void accept_numeric_reply(const char *p)
{
    int first = read_field(&p);
    if (first < 0) {
        return;
    }
    if (step == ATTACH_QUERY) {
        if (*p || first > 1) {
            return;
        }
        attach_state = (u8)first;
        printf("[4G] packet attached=%d\n", first);
        got_payload = 1;
        return;
    }
    if (*p != ',') {
        return;
    }
    p++;
    int second = read_field(&p);
    if (second < 0) {
        return;
    }
    if (step == SIGNAL_QUERY) {
        if (*p || (first > 31 && first != 99) || (second > 7 && second != 99)) {
            return;
        }
        printf("[4G] csq rssi=%d ber=%d\n", first, second);
    } else if (step == REG_QUERY) {
        if ((*p && *p != ',') || first > 5 || second > 10) {
            return;
        }
        reg_status = second;
        printf("[4G] cereg stat=%d\n", second);
    } else if (step == ACTIVE_QUERY && *p == '\0' && second <= 1) {
        if (++active_lines == 1) {
            memset(active_contexts, 0, sizeof(active_contexts));
            active_context_has_address = cid1_has_address = 0;
            active_context_count = 0;
        }
        active_contexts[first >> 3] |= (u8)(1u << (first & 7));
        printf("[4G] pdp active cid=%d state=%d\n", first, second);
        if (!second) {
            active_contexts[first >> 3] &= (u8)~(1u << (first & 7));
        } else {
            active_context_count++;
        }
    } else {
        return;
    }
    got_payload = 1;
}

static int read_address_field(const char **cursor, char *value, unsigned capacity)
{
    const char *p = skip_spaces(*cursor);
    unsigned used = 0;
    if (*p == '"') {
        p++;
        while (*p && *p != '"') {
            if (used + 1 < capacity) {
                value[used++] = *p;
            }
            p++;
        }
        if (*p != '"') {
            return 0;
        }
        p++;
    } else {
        while (*p && *p != ',') {
            if (used + 1 < capacity) {
                value[used++] = *p;
            }
            p++;
        }
        while (used && value[used - 1] == ' ') {
            used--;
        }
    }
    value[used] = '\0';
    *cursor = skip_spaces(p);
    return 1;
}

static int ipv4_address_is_assigned(const char *address)
{
    unsigned nonzero = 0;
    for (unsigned octet = 0; octet < 4; octet++) {
        unsigned value = 0, digits = 0;
        while (*address >= '0' && *address <= '9') {
            value = value * 10 + (*address++ - '0');
            if (++digits > 3 || value > 255) {
                return 0;
            }
        }
        if (!digits) {
            return 0;
        }
        nonzero |= value;
        if (octet != 3) {
            if (*address++ != '.') {
                return 0;
            }
        }
    }
    return !*address && nonzero;
}

static int ipv6_address_is_assigned(const char *address)
{
    unsigned groups = 0, compressed = 0, nonzero = 0;
    const char *p = address;
    if (!*p) {
        return 0;
    }
    if (*p == ':') {
        if (p[1] != ':') {
            return 0;
        }
        compressed = 1;
        p += 2;
    }
    while (*p) {
        unsigned digits = 0, value = 0;
        while ((*p >= '0' && *p <= '9') ||
               (*p >= 'a' && *p <= 'f') ||
               (*p >= 'A' && *p <= 'F')) {
            unsigned digit = *p <= '9' ? (unsigned)(*p - '0') :
                             (*p <= 'F' ? (unsigned)(*p - 'A' + 10) :
                                          (unsigned)(*p - 'a' + 10));
            value = (value << 4) | digit;
            p++;
            if (++digits > 4) {
                return 0;
            }
        }
        if (!digits || ++groups > 8) {
            return 0;
        }
        nonzero |= value;
        if (!*p) {
            break;
        }
        if (*p++ != ':') {
            return 0;
        }
        if (*p == ':') {
            if (compressed) {
                return 0;
            }
            compressed = 1;
            p++;
            if (!*p) {
                break;
            }
        } else if (!*p) {
            return 0;
        }
    }
    return (compressed ? groups < 8 : groups == 8) && nonzero;
}

static int address_is_assigned(const char *address)
{
    return ipv4_address_is_assigned(address) || ipv6_address_is_assigned(address);
}

static void accept_pdp_address(const char *p)
{
    int cid = read_field(&p);
    if (cid < 0 || cid > 255) {
        return;
    }
    pdp_ip1[0] = pdp_ip2[0] = '\0';
    if (*p == ',') {
        p++;
        if (!read_address_field(&p, pdp_ip1, sizeof(pdp_ip1))) {
            return;
        }
        if (*p == ',') {
            p++;
            if (!read_address_field(&p, pdp_ip2, sizeof(pdp_ip2))) {
                return;
            }
        }
    }
    if (*p) {
        return;
    }
    address_lines++;
    printf("[4G] pdp addr cid=%d ip1=%s ip2=%s\n", cid, pdp_ip1, pdp_ip2);
    if ((active_contexts[cid >> 3] & (1u << (cid & 7))) &&
        (address_is_assigned(pdp_ip1) || address_is_assigned(pdp_ip2))) {
        active_context_has_address = 1;
        if (cid == 1) {
            cid1_has_address = 1;
        }
    }
}

static int read_quoted_field(const char **cursor, char *value, unsigned capacity)
{
    const char *p = skip_spaces(*cursor);
    if (*p++ != '"') {
        return 0;
    }
    unsigned length = 0;
    while (*p && *p != '"') {
        if (length + 1 >= capacity) {
            return 0;
        }
        value[length++] = *p++;
    }
    if (*p != '"') {
        return 0;
    }
    value[length] = '\0';
    *cursor = skip_spaces(p + 1);
    return 1;
}

static const char *accept_dns_result(const char *p)
{
    if (*p == '"') {
        if (!read_quoted_field(&p, dns_domain, sizeof(dns_domain))) {
            return "dns_invalid_result";
        }
        if (strcmp(dns_domain, "joyinside.com")) {
            return NULL;
        }
    } else {
        // The manual also shows an unquoted domain when DNS fails.
        if (strcmp(p, "joyinside.com")) {
            return NULL;
        }
        strcpy(dns_domain, "joyinside.com");
        p += strlen(p);
    }
    unsigned addresses = 0;
    int assigned = 0;
    while (*p == ',') {
        p++;
        if (++addresses > 4 || !read_quoted_field(&p, dns_ip, sizeof(dns_ip))) {
            return "dns_invalid_result";
        }
        printf("[4G] dns address%u=%s\n", addresses, dns_ip);
        assigned |= address_is_assigned(dns_ip);
    }
    if (*p) {
        return "dns_invalid_result";
    }
    printf("[4G] dns domain=%s addresses=%u\n", dns_domain, addresses);
    dns_result = assigned ? 1 : 2;
    if (dns_command_ok) {
        if (dns_result == 1) {
            step = DONE;
            return NULL;
        }
        return "dns_no_address";
    }
    return NULL;
}

// Keep the first handshake milestone and wait for a terminal OK for each
// query. Reissue the same read-only query while SIM or LTE is starting up.
static const char *complete_command(void)
{
    if (step == DNS_QUERY) {
        printf("[4G] RX OK cmd=%s\n", commands[step]);
        waiting = 0;
        dns_command_ok = 1;
        if (dns_result) {
            if (dns_result == 1) {
                step = DONE;
                return NULL;
            }
            return "dns_no_address";
        }
        return NULL;
    }
    if (step != SYNC && !got_payload &&
        step != CONTEXT_QUERY && step != ACTIVE_QUERY && step != ADDRESS_QUERY) {
        return step <= REVISION ? "missing_identity" : "missing_query_result";
    }
    printf("[4G] RX OK cmd=%s\n", commands[step]);
    waiting = got_payload = 0;
    if (step == SIM_QUERY && sim_state != SIM_READY) {
        if (sim_state == SIM_UNAVAILABLE) {
            return "sim_not_ready";
        }
        return attempts < SIM_TRIES ? NULL : "sim_start_timeout";
    }
    if (step == REG_QUERY && reg_status != 1 && reg_status != 5) {
        if (reg_status == 3) {
            return "registration_denied";
        }
        return attempts < REG_TRIES ? NULL : "registration_timeout";
    }
    if (step == CONTEXT_QUERY) {
        printf("[4G] pdp config lines=%u\n", (unsigned)config_lines);
    } else if (step == ACTIVE_QUERY) {
        printf("[4G] pdp active lines=%u\n", (unsigned)active_lines);
    } else if (step == ADDRESS_QUERY) {
        printf("[4G] pdp address lines=%u\n", (unsigned)address_lines);
        if (attach_state != 1) {
            return "packet_not_attached";
        }
        if (!active_context_count) {
            return "no_active_pdp";
        }
        if (!active_context_has_address) {
            return "no_active_pdp_ip";
        }
        puts("[4G] PASS packet data context IP\n");
        if (!cid1_has_address) {
            return "cid1_no_active_ip";
        }
    }
    if (step == REVISION) {
        puts("[4G] PASS AT model revision\n");
    }
    step++;
    attempts = 0;
    return NULL;
}

// SIM startup may return a plain ERROR in the modem's default error mode.
// With extended errors, retry busy/not-ready only. Preserve the raw error.
static int sim_start_error(const char *reply)
{
    if (!strcmp(reply, "ERROR")) {
        return 1;
    }
    if (strncmp(reply, "+CME ERROR:", 11)) {
        return 0;
    }
    const char *value = skip_spaces(reply + 11);
    return !strcmp(value, "14") || !strcmp(value, "SIM busy") ||
           !strcmp(value, "SIM not ready");
}

static const char *accept_line(void)
{
    if (!strcmp(line, commands[step])) {
        return NULL;
    }
    if (step == DNS_QUERY && attempts && (waiting || dns_command_ok) &&
        !strncmp(line, "+MDNSGIP:", 9)) {
        return accept_dns_result(skip_spaces(line + 9));
    }
    if (!waiting) {
        return NULL;
    }
    if (!strcmp(line, "ERROR") || !strncmp(line, "+CME ERROR", 10)) {
        printf("[4G] RX %s\n", line);
        if (step == SIM_QUERY && sim_start_error(line)) {
            waiting = got_payload = 0;
            return attempts < SIM_TRIES ? NULL : "sim_query_failed";
        }
        return "modem_error";
    }
    if (!strcmp(line, "OK")) {
        return complete_command();
    }
    if (step == SIM_QUERY && !strncmp(line, "+CPIN:", 6)) {
        const char *value = skip_spaces(line + 6);
        if (*value) {
            printf("[4G] sim=%s\n", value);
            sim_state = SIM_UNAVAILABLE;
            if (!strcmp(value, "READY")) {
                sim_state = SIM_READY;
            } else if (!strcmp(value, "NOT READY")) {
                sim_state = SIM_INITIALIZING;
            }
            got_payload = 1;
        }
    } else if (step == SIGNAL_QUERY && !strncmp(line, "+CSQ:", 5)) {
        accept_numeric_reply(line + 5);
    } else if (step == REG_QUERY && !strncmp(line, "+CEREG:", 7)) {
        accept_numeric_reply(line + 7);
    } else if (step == ATTACH_QUERY && !strncmp(line, "+CGATT:", 7)) {
        accept_numeric_reply(line + 7);
    } else if (step == CONTEXT_QUERY && !strncmp(line, "+CGDCONT:", 9)) {
        const char *config = skip_spaces(line + 9);
        printf("[4G] pdp config %s\n", config);
        config_lines++;
    } else if (step == ACTIVE_QUERY && !strncmp(line, "+CGACT:", 7)) {
        accept_numeric_reply(line + 7);
    } else if (step == ADDRESS_QUERY && !strncmp(line, "+CGPADDR:", 9)) {
        accept_pdp_address(line + 9);
    } else if ((step == MODEL || step == REVISION) && line[0] != '+' && line[0] != '^') {
        for (unsigned i = 0; line[i]; i++) {
            if (line[i] >= '0' && line[i] <= '9') {
                printf("[4G] %s=%s\n", step == MODEL ? "model" : "revision", line);
                got_payload = 1;
                break;
            }
        }
    }
    return NULL;
}

static void modem_tick(void *priv)
{
    int n = uart_recv_bytes(UART_NUM_1, modem_rx_chunk, sizeof(modem_rx_chunk));
    if (n < 0 || rx_overflow) {
        finish_probe(n < 0 ? "rx_error" : "rx_overflow");
        return;
    }
    // Count bytes delivered by UART1 before text framing, including binary and echo.
    if (n > 0) {
        if (rx_bytes < sizeof(rx_prefix)) {
            unsigned keep = MIN((unsigned)n, sizeof(rx_prefix) - rx_bytes);
            memcpy(rx_prefix + rx_bytes, modem_rx_chunk, keep);
        }
        rx_bytes += (unsigned)n;
    }
    for (int i = 0; i < n; i++) {
        u8 c = modem_rx_chunk[i];
        if (c == '\r' || c == '\n') {
            while (used && line[used - 1] == ' ') {
                used--;
            }
            if (used && !drop_line) {
                line[used] = 0;
                const char *err = accept_line();
                if (err || step == DONE) {
                    finish_probe(err);
                    return;
                }
            }
            used = drop_line = 0;
        } else if ((c < 32 && c != '\t') || c > 126 || used >= sizeof(line) - 1) {
            drop_line = 1;
        } else if (!drop_line) {
            line[used++] = c == '\t' ? ' ' : c;
        }
    }
    u32 now = timer_get_ms();
    if (waiting && now - last_send < (step == SYNC ? 1000u : 3000u)) {
        return;
    }
    if (!waiting && step == DNS_QUERY && dns_command_ok && !dns_result) {
        if (now - last_send < DNS_TIMEOUT_MS) {
            return;
        }
        finish_probe("dns_timeout");
        return;
    }
    if (waiting && (step != SYNC || attempts >= 30)) {
        finish_probe("timeout");
        if (step == SYNC && rx_bytes == 0) {
            start_pb4_scope();
        }
        return;
    }
    if (!waiting && attempts) {
        u32 interval = step == SIM_QUERY ? SIM_INTERVAL_MS : REG_INTERVAL_MS;
        if (now - last_send < interval) {
            return;
        }
    }
    if (uart_is_send_complete(UART_NUM_1) != 1) {
        finish_probe("tx_error");
        return;
    }
    unsigned len = strlen(commands[step]);
    if (len + 1 > sizeof(modem_tx)) {
        finish_probe("tx_too_long");
        return;
    }
    memcpy(modem_tx, commands[step], len);
    modem_tx[len++] = '\r';
    if (uart_send_bytes(UART_NUM_1, modem_tx, len) != len) {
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
