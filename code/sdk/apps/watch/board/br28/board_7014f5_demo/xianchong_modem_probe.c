#include "app_config.h"

#ifdef CONFIG_BOARD_XIANCHONG
#include "system/includes.h"
#include "asm/power/p11.h"
#include "../uart_v1.h"

// U3 main UART0 is on the 1.8 V side of Q1/Q8. JL UART0 and UART2
// are already used by the log and the wake-word chip respectively.
enum {
    SYNC, MODEL, REVISION, SIM_QUERY, REG_QUERY, SIGNAL_QUERY,
    ATTACH_QUERY, CONTEXT_QUERY, ACTIVE_QUERY, ADDRESS_QUERY, DNS_QUERY,
    DNS_WS_QUERY, TCP_OPEN, TCP_CLOSE, CLOCK_QUERY, TIMEZONE_QUERY, SSL_CAPABILITIES,
    SSL_AUTH, SSL_CERT, SSL_VERSION, SSL_IGNORESTAMP, SSL_IGNOREVERIFY, SSL_SNI,
    SSL_SOCKET, SSL_CERT_LIST, CA_WRITE, CA_READ, TLS_SET, TLS_VERIFY, TLS_OPEN, TLS_CLOSE,
    TLS_IP_OPEN, TLS_IP_CLOSE, DONE
};
// Windows ROOT GlobalSign Root CA - R3. DER SHA-256:
// cbb522d7b7f127ad6a0113865bdf1cd4102e7d0759af635a7cf4720dc963c53b
// The UART DMA reads the entire PEM from aligned, writable memory.
static char root_ca_pem[] __attribute__((aligned(4))) =
    "-----BEGIN CERTIFICATE-----\r\n"
    "MIIDXzCCAkegAwIBAgILBAAAAAABIVhTCKIwDQYJKoZIhvcNAQELBQAwTDEgMB4G\r\n"
    "A1UECxMXR2xvYmFsU2lnbiBSb290IENBIC0gUjMxEzARBgNVBAoTCkdsb2JhbFNp\r\n"
    "Z24xEzARBgNVBAMTCkdsb2JhbFNpZ24wHhcNMDkwMzE4MTAwMDAwWhcNMjkwMzE4\r\n"
    "MTAwMDAwWjBMMSAwHgYDVQQLExdHbG9iYWxTaWduIFJvb3QgQ0EgLSBSMzETMBEG\r\n"
    "A1UEChMKR2xvYmFsU2lnbjETMBEGA1UEAxMKR2xvYmFsU2lnbjCCASIwDQYJKoZI\r\n"
    "hvcNAQEBBQADggEPADCCAQoCggEBAMwldpB5BngiFvXAg7aEyiie/QV2EcWtiHL8\r\n"
    "RgJDx7KKnQRfJMsuS+FggkbhUqsMgUdwbN1k0ev1LKMPgj0MK66X17YUhhB5uzsT\r\n"
    "gHeMCOFJ0mpiLx9e+pZo34knlTifBtc+ycsmWQ1z3rDI6SYOgxXG71uL0gRgykmm\r\n"
    "KPZpO/bLyCiR5Z2KYVc3rHQU3HTgOu5yLy6c+9C7v/U9AOEGM+iCK65TpjoWc4zd\r\n"
    "QQ4gOsC0p6Hpsk+QLjJg6VfLuQSSaGjlOCZgdbKfd/+RFO+uIEn8rUAVSNECMWEZ\r\n"
    "XriX7613t2Saer9fwRPvm2L7DWzgVGkWqQPabumDk3F2xmmFghcCAwEAAaNCMEAw\r\n"
    "DgYDVR0PAQH/BAQDAgEGMA8GA1UdEwEB/wQFMAMBAf8wHQYDVR0OBBYEFI/wS3+o\r\n"
    "LkUkrk1Q+mOai97i3Ru8MA0GCSqGSIb3DQEBCwUAA4IBAQBLQNvAUKr+yAzv95ZU\r\n"
    "RUm7lgAJQayzE4aGKAczymvmdLm6AC2upArT9fHxD4q/c2dKg8dEe3jgr25sbwMp\r\n"
    "jjM5RcOO5LlXbKr8EpbsU8Yt5CRsuZRj+9xTaGdWPoO4zzUhw8lo/s7awlOqzJCK\r\n"
    "6fBdRoyV3XpYKBovHd7NADdBj+1EbddTKJd+82cEHhXXipa0095MJ6RMG3NzdvQX\r\n"
    "mcIfeg7jLQitChws/zyrVQ4PkX4268NXSb7hLi18YIvDQVETI53O9zJrlAGomecs\r\n"
    "Mx86OyXShkDOOyyGeMlhLxS67ttVb9+E7gUJTb0o2HLO02JQZR7rkpeDMdmztcpH\r\n"
    "WD9f\r\n"
    "-----END CERTIFICATE-----\r\n";
#define ROOT_CA_NAME "xc_gsr3.cer"
// Socket 0 remains the plain TCP probe. The TLS probe exclusively uses socket/context 1.
static const struct {
    const char *key;
    const char *value;
} tls_settings[] = {
    { "auth", "1" },
    { "version", "3" },       // TLS 1.2
    { "ignorestamp", "0" },
    { "ignoreverify", "0" },
    { "session", "0" },       // Full handshake on each test
    { "cert", "\"" ROOT_CA_NAME "\"" },
    { "ssl", "1,1" },         // MIPCFG socket enable, SSL context
};
static char tls_config_command[96];
static unsigned tls_setting;
static char ca_write_command[64];
static char tcp_open_command[96];
static char tls_ip_open_command[64];
static const char *const commands[] = {
    "AT", "AT+CGMM", "AT+CGMR", "AT+CPIN?", "AT+CEREG?", "AT+CSQ",
    "AT+CGATT?", "AT+CGDCONT?", "AT+CGACT?", "AT+CGPADDR",
    "AT+MDNSGIP=\"joyinside.com\",1",
    "AT+MDNSGIP=\"ws.joyinside.com\",1",
    tcp_open_command,
    "AT+MIPCLOSE=0",
    "AT+CCLK?",
    "AT+CTZU?",
    "AT+MSSLCFG=?",
    "AT+MSSLCFG=\"auth\",0",
    "AT+MSSLCFG=\"cert\",0",
    "AT+MSSLCFG=\"version\",0",
    "AT+MSSLCFG=\"ignorestamp\",0",
    "AT+MSSLCFG=\"ignoreverify\",0",
    "AT+MSSLCFG=\"sni\",0",
    "AT+MIPCFG=\"ssl\",0",
    "AT+MSSLLIST=1",
    ca_write_command,
    "AT+MSSLCERTRD=\"" ROOT_CA_NAME "\"",
    tls_config_command, tls_config_command,
    "AT+MIPOPEN=1,\"TCP\",\"ws.joyinside.com\",443,60,0",
    "AT+MIPCLOSE=1",
    tls_ip_open_command,
    "AT+MIPCLOSE=1"
};
enum { SIM_TRIES = 10, SIM_INTERVAL_MS = 2000, REG_TRIES = 25, REG_INTERVAL_MS = 5000 };
enum { DNS_TIMEOUT_MS = 130000, TCP_TIMEOUT_MS = 65000, TLS_OPEN_TIMEOUT_MS = 365000 };
enum { SIM_UNAVAILABLE, SIM_READY, SIM_INITIALIZING };
enum { ASYNC_PENDING, ASYNC_SUCCESS, ASYNC_FAILURE, DNS_NO_IPV4, TLS_CERT_ERROR, IP_RESULT_CONFLICT };
enum { IP_QUIET_MS = 100, IP_DRAIN_LIMIT_MS = 3000 };
static u8 modem_rx_dma[2048] __attribute__((aligned(4)));
static u8 modem_rx_chunk[256];
static u8 modem_tx[96] __attribute__((aligned(4)));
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
static u8 async_command_ok, async_result, tcp_disconnected;
static u8 diagnostic_errors;
static u8 ca_exists, ca_prompt, ca_sent, ca_read_header;
static unsigned ca_read_bytes;
static u32 ca_read_activity;
static char pdp_ip1[48], pdp_ip2[48];
static char dns_domain[256], dns_ip[48], dns_ws_ipv4[16];
static const char *open_failure;
static u8 failed_open_step;
static const char *ip_outcome = "inconclusive", *ip_close_status = "not_attempted";
static u8 ip_wait_for_quiet;
static u32 ip_wait_started, ip_last_rx;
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
        if (open_failure && step != failed_open_step) {
            printf("[4G] FAIL cmd=%s reason=%s\n", commands[failed_open_step], open_failure);
        }
        printf("[4G] FAIL cmd=%s reason=%s\n", commands[step], reason);
    }
    if (step >= TLS_IP_OPEN) {
        printf("[4G] TLS IP literal END outcome=%s close=%s\n", ip_outcome, ip_close_status);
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

// Certificate file sizes can exceed the 0..255 range used by numeric AT fields.
static int certificate_length(const char *p)
{
    p = skip_spaces(p);
    if (*p < '0' || *p > '9') {
        return -1;
    }
    int length = 0;
    while (*p >= '0' && *p <= '9') {
        length = 10 * length + (*p++ - '0');
        if (length > 8192) {
            return -1;
        }
    }
    return *skip_spaces(p) ? -1 : length;
}

static const char *accept_certificate_entry(void)
{
    const char *p = line;
    char name[65];
    if (strncmp(p, "+MSSLLIST:", 10)) {
        return "ca_list_unexpected";
    }
    p += 10;
    if (!read_quoted_field(&p, name, sizeof(name)) || !*name || *p++ != ',') {
        return "ca_list_invalid";
    }
    int length = certificate_length(p);
    if (length < 0) {
        return "ca_list_invalid";
    }
    // Do not create an entry if a filename could alias ours on a case-insensitive FS.
    unsigned i;
    for (i = 0; name[i]; i++) {
        if (name[i] == '/' || name[i] == '\\' || name[i] == ':') {
            return "ca_list_invalid";
        }
        if (name[i] >= 'A' && name[i] <= 'Z') {
            name[i] += 'a' - 'A';
        }
    }
    if (name[i - 1] == ' ' || name[i - 1] == '.') {
        return "ca_list_invalid";
    }
    if (!strcmp(name, ROOT_CA_NAME)) {
        if (ca_exists || length != sizeof(root_ca_pem) - 1) {
            return "ca_list_conflict";
        }
        ca_exists = 1;
    }
    return NULL;
}

static int is_socket_open(void)
{
    return step == TCP_OPEN || step == TLS_OPEN || step == TLS_IP_OPEN;
}

static int is_socket_close(void)
{
    return step == TCP_CLOSE || step == TLS_CLOSE || step == TLS_IP_CLOSE;
}

static int is_async_query(void)
{
    return step == DNS_QUERY || step == DNS_WS_QUERY || is_socket_open() || is_socket_close();
}

static int current_socket_id(void)
{
    return step >= TLS_OPEN;
}

static void prepare_tls_config_command(void)
{
    const char *key = tls_settings[tls_setting].key;
    const char *name = !strcmp(key, "ssl") ? "MIPCFG" : "MSSLCFG";
    snprintf(tls_config_command, sizeof(tls_config_command), "AT+%s=\"%s\",1%s%s",
             name, key, step == TLS_SET ? "," : "",
             step == TLS_SET ? tls_settings[tls_setting].value : "");
}

static int tls_config_matches(const char *p)
{
    const char *key = tls_settings[tls_setting].key;
    char field[65];
    if (!read_quoted_field(&p, field, sizeof(field)) || strcmp(field, key) || *p++ != ',' ||
        read_field(&p) != 1 || *p++ != ',') {
        return 0;
    }
    if (!strcmp(key, "cert")) {
        if (!read_quoted_field(&p, field, sizeof(field)) || strcmp(field, ROOT_CA_NAME)) {
            return 0;
        }
        // A server-only context has no client certificate or private key.
        for (unsigned i = 0; i < 2; i++) {
            if (*p++ != ',' || !read_quoted_field(&p, field, sizeof(field)) ||
                (*field && strcmp(field, "NULL"))) {
                return 0;
            }
        }
    } else if (!strcmp(key, "ssl")) {
        if (read_field(&p) != 1 || *p++ != ',' || read_field(&p) != 1) {
            return 0;
        }
    } else if (read_field(&p) != tls_settings[tls_setting].value[0] - '0') {
        return 0;
    }
    return !*p;
}

static void close_after_open_failure(const char *reason);

static void wait_for_ip_uart_quiet(void)
{
    if (!ip_wait_for_quiet) {
        ip_wait_for_quiet = 1;
        ip_wait_started = ip_last_rx = timer_get_ms();
    }
}

static const char *complete_async_result(void)
{
    if (!async_command_ok || !async_result) {
        return NULL;
    }
    if (async_result == DNS_NO_IPV4) {
        puts("[4G] PASS DNS ws.joyinside.com\n");
        return "dns_no_ipv4";
    }
    if (async_result == IP_RESULT_CONFLICT) {
        close_after_open_failure("tls_ip_conflicting_results");
        return NULL;
    }
    if (async_result == TLS_CERT_ERROR) {
        ip_outcome = "certificate_error_752";
        step = DONE;
        return NULL;
    }
    if (async_result == ASYNC_FAILURE) {
        if (step == DNS_QUERY || step == DNS_WS_QUERY) {
            return "dns_no_address";
        }
        if (current_socket_id() == 1) {
            return is_socket_open() ? "tls_open_failed" : "tls_close_failed";
        }
        return step == TCP_OPEN ? "tcp_open_failed" : "tcp_close_failed";
    }
    if (is_socket_open() && tcp_disconnected) {
        close_after_open_failure(current_socket_id() ? "tls_disconnected" : "tcp_disconnected");
        return NULL;
    }
    if (step == DNS_QUERY) {
        puts("[4G] PASS DNS joyinside.com\n");
    } else if (step == DNS_WS_QUERY) {
        puts("[4G] PASS DNS ws.joyinside.com\n");
        snprintf(tcp_open_command, sizeof(tcp_open_command),
                 "AT+MIPOPEN=0,\"TCP\",\"%s\",443,60,0", dns_ws_ipv4);
    } else if (step == TCP_OPEN) {
        puts("[4G] PASS TCP ws.joyinside.com:443 id=0\n");
    } else if (step == TLS_OPEN) {
        puts("[4G] PASS TLS handshake ws.joyinside.com:443 id=1\n");
    } else if (step == TLS_IP_OPEN) {
        ip_outcome = "accepted";
    } else if (step == TLS_IP_CLOSE) {
        ip_close_status = "closed";
    }
    if (is_socket_close() && open_failure) {
        printf("[4G] %s cleanup closed id=%d\n",
               current_socket_id() ? "TLS" : "TCP", current_socket_id());
        step = failed_open_step;
        return open_failure;
    }
    if (step == TCP_CLOSE) {
        puts("[4G] PASS TCP close id=0\n");
        puts("[4G] TLS diagnostic BEGIN read-only\n");
    } else if (step == TLS_CLOSE) {
        puts("[4G] PASS TLS close id=1\n");
        snprintf(tls_ip_open_command, sizeof(tls_ip_open_command),
                 "AT+MIPOPEN=1,\"TCP\",\"%s\",443,60,0", dns_ws_ipv4);
        printf("[4G] TLS IP literal BEGIN target=%s:443 context=1 socket=1\n", dns_ws_ipv4);
        // The next OPEN reuses id 1. Drain any queued URCs from the domain open/close.
        wait_for_ip_uart_quiet();
    }
    step++;
    attempts = async_command_ok = async_result = tcp_disconnected = 0;
    return NULL;
}

static const char *collect_socket_response(void)
{
    if (step == TLS_IP_OPEN && async_result && async_command_ok) {
        // Keep reading this transaction before classifying or closing the socket.
        wait_for_ip_uart_quiet();
        return NULL;
    }
    return complete_async_result();
}

static void record_socket_result(u8 status)
{
    if (step == TLS_IP_OPEN && async_result && async_result != status) {
        status = IP_RESULT_CONFLICT;
    }
    async_result = status;
}

static const char *accept_dns_result(const char *p)
{
    const char *domain = step == DNS_QUERY ? "joyinside.com" : "ws.joyinside.com";
    if (*p == '"') {
        if (!read_quoted_field(&p, dns_domain, sizeof(dns_domain))) {
            return "dns_invalid_result";
        }
        if (strcmp(dns_domain, domain)) {
            return NULL;
        }
    } else {
        // The manual also shows an unquoted domain when DNS fails.
        if (strcmp(p, domain)) {
            return NULL;
        }
        strcpy(dns_domain, domain);
        p += strlen(p);
    }
    unsigned addresses = 0;
    int assigned = 0;
    if (step == DNS_WS_QUERY) {
        dns_ws_ipv4[0] = '\0';
    }
    while (*p == ',') {
        p++;
        if (++addresses > 4 || !read_quoted_field(&p, dns_ip, sizeof(dns_ip))) {
            return "dns_invalid_result";
        }
        printf("[4G] dns address%u=%s\n", addresses, dns_ip);
        assigned |= address_is_assigned(dns_ip);
        if (step == DNS_WS_QUERY && !dns_ws_ipv4[0] && ipv4_address_is_assigned(dns_ip)) {
            strcpy(dns_ws_ipv4, dns_ip);
        }
    }
    if (*p) {
        return "dns_invalid_result";
    }
    printf("[4G] dns domain=%s addresses=%u\n", dns_domain, addresses);
    async_result = assigned ? ASYNC_SUCCESS : ASYNC_FAILURE;
    if (step == DNS_WS_QUERY && assigned && !dns_ws_ipv4[0]) {
        async_result = DNS_NO_IPV4;
    }
    return complete_async_result();
}

static const char *accept_tcp_result(const char *p)
{
    int id = read_field(&p);
    if (id < 0) {
        return "tcp_invalid_result";
    }
    if (id != current_socket_id()) {
        return NULL;
    }
    u8 status = ASYNC_SUCCESS;
    const char *result = "0";
    if (*p == ',') {
        p = skip_spaces(p + 1);
        result = p;
        if (*p < '0' || *p > '9') {
            return "tcp_invalid_result";
        }
        // Preserve the full modem code for logging; read_field only accepts 0..255.
        while (*p == '0') {
            p++;
        }
        const char *digits = p;
        while (*p >= '0' && *p <= '9') {
            p++;
        }
        if (p != digits) {
            status = ASYNC_FAILURE;
            if (step == TLS_IP_OPEN && p - digits == 3 && !memcmp(digits, "752", 3)) {
                status = TLS_CERT_ERROR;
            }
        }
        p = skip_spaces(p);
    } else if (is_socket_open()) {
        return "tcp_invalid_result";
    }
    if (*p) {
        return "tcp_invalid_result";
    }
    printf("[4G] %s %s id=%d result=%s\n", id ? "tls" : "tcp",
           is_socket_open() ? "open" : "close", id, result);
    record_socket_result(status);
    return collect_socket_response();
}

// Keep the first handshake milestone and wait for a terminal OK for each
// query. Reissue the same read-only query while SIM or LTE is starting up.
static const char *complete_command(void)
{
    if (step == CA_WRITE || step == CA_READ) {
        if (step == CA_WRITE && !ca_sent) {
            return "ca_missing_prompt";
        }
        if (step == CA_READ && (!ca_read_header || ca_read_bytes != sizeof(root_ca_pem) - 1)) {
            return "ca_read_incomplete";
        }
        if (step == CA_READ) {
            puts("[4G] PASS CA readback " ROOT_CA_NAME "\n");
        }
        waiting = attempts = 0;
        step++;
        if (step == TLS_SET) {
            prepare_tls_config_command();
        }
        return NULL;
    }
    if (step == TLS_SET || step == TLS_VERIFY) {
        if (step == TLS_VERIFY && !got_payload) {
            return "tls_config_missing";
        }
        printf("[4G] RX OK cmd=%s\n", commands[step]);
        waiting = attempts = got_payload = 0;
        if (++tls_setting == sizeof(tls_settings) / sizeof(tls_settings[0])) {
            tls_setting = 0;
            step++;
        }
        if (step == TLS_OPEN) {
            puts("[4G] TLS config verified context=1 socket=1\n");
        } else {
            prepare_tls_config_command();
        }
        return NULL;
    }
    if (step >= CLOCK_QUERY && step <= SSL_CERT_LIST) {
        printf("[4G] diagnostic cmd=%s result=OK\n", commands[step]);
        waiting = attempts = 0;
        if (step == SSL_CERT_LIST) {
            printf("[4G] TLS diagnostic END errors=%u\n", (unsigned)diagnostic_errors);
            printf("[4G] CA store %s name=%s\n", ca_exists ? "existing" : "new", ROOT_CA_NAME);
            snprintf(ca_write_command, sizeof(ca_write_command),
                     "AT+MSSLCERTWR=\"" ROOT_CA_NAME "\",0,%u", (unsigned)sizeof(root_ca_pem) - 1);
            step = ca_exists ? CA_READ : CA_WRITE;
            return NULL;
        }
        step++;
        return NULL;
    }
    if (is_async_query()) {
        printf("[4G] RX OK cmd=%s\n", commands[step]);
        waiting = 0;
        async_command_ok = 1;
        return collect_socket_response();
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

static void close_after_open_failure(const char *reason)
{
    open_failure = reason;
    failed_open_step = step;
    printf("[4G] %s open uncertain reason=%s, attempting close id=%d\n",
           current_socket_id() ? "TLS" : "TCP", reason, current_socket_id());
    step++;  // Each open step is followed by its matching close step.
    waiting = attempts = async_command_ok = async_result = 0;
}

static const char *accept_line(void)
{
    if (!strcmp(line, commands[step])) {
        return NULL;
    }
    if (step >= TLS_SET && !strcmp(line, "+MATREADY")) {
        return "modem_restarted";
    }
    if ((is_socket_open() || is_socket_close()) &&
        !strncmp(line, "+MIPURC:", 8)) {
        const char *p = skip_spaces(line + 8);
        if (!strncmp(p, "\"disconn\",", 10)) {
            p += 10;
            int id = read_field(&p);
            if (id == current_socket_id()) {
                printf("[4G] %s disconnected id=%d details=%s\n", id ? "tls" : "tcp", id, p);
                if (is_socket_open() && attempts) {
                    tcp_disconnected = 1;
                }
            }
        }
    }
    if (is_async_query() && attempts &&
        (waiting || async_command_ok)) {
        if ((step == DNS_QUERY || step == DNS_WS_QUERY) &&
            !strncmp(line, "+MDNSGIP:", 9)) {
            return accept_dns_result(skip_spaces(line + 9));
        }
        if (is_socket_open() && !strncmp(line, "+MIPOPEN:", 9)) {
            const char *err = accept_tcp_result(skip_spaces(line + 9));
            if (step == TLS_IP_OPEN && err) {
                printf("[4G] TLS IP literal invalid response %s\n", line);
                record_socket_result(IP_RESULT_CONFLICT);
                return collect_socket_response();
            }
            return err;
        }
        if (is_socket_close() && !strncmp(line, "+MIPCLOSE:", 10)) {
            return accept_tcp_result(skip_spaces(line + 10));
        }
    }
    int modem_error = !strcmp(line, "ERROR") || !strncmp(line, "+CME ERROR", 10);
    // Some modems report a terminal CME instead of a socket result, even after OK.
    if (!waiting && !(step == TLS_IP_OPEN && async_command_ok && modem_error)) {
        return NULL;
    }
    if (modem_error) {
        printf("[4G] RX %s\n", line);
        if (step >= CLOCK_QUERY && step <= SSL_CERT_LIST) {
            printf("[4G] diagnostic cmd=%s result=%s\n", commands[step], line);
            diagnostic_errors++;
            if (step == SSL_CERT_LIST) {
                printf("[4G] TLS diagnostic END errors=%u\n", (unsigned)diagnostic_errors);
                return "ca_list_failed";
            }
            waiting = attempts = 0;
            step++;
            return NULL;
        }
        if (step == TLS_IP_OPEN) {
            int certificate_error = !strncmp(line, "+CME ERROR:", 11) &&
                                    !strcmp(skip_spaces(line + 11), "752");
            record_socket_result(certificate_error ? TLS_CERT_ERROR : ASYNC_FAILURE);
            waiting = 0;
            async_command_ok = 1; // A terminal CME/ERROR completes the AT command.
            return collect_socket_response();
        }
        if (is_socket_open() && async_result == ASYNC_SUCCESS) {
            close_after_open_failure("modem_error");
            return NULL;
        }
        if (step == SIM_QUERY && sim_start_error(line)) {
            waiting = got_payload = 0;
            return attempts < SIM_TRIES ? NULL : "sim_query_failed";
        }
        return "modem_error";
    }
    if (!strcmp(line, "OK")) {
        return complete_command();
    }
    if (step == TLS_VERIFY) {
        const char *prefix = !strcmp(tls_settings[tls_setting].key, "ssl") ? "+MIPCFG:" : "+MSSLCFG:";
        unsigned length = strlen(prefix);
        if (!strncmp(line, prefix, length)) {
            printf("[4G] TLS config RX %s\n", line);
            if (!tls_config_matches(line + length)) {
                return "tls_config_mismatch";
            }
            got_payload = 1;
        }
        return NULL;
    }
    if (step == CA_READ) {
        return "ca_read_unexpected";
    }
    if (step >= CLOCK_QUERY && step <= SSL_CERT_LIST) {
        printf("[4G] diagnostic cmd=%s RX %s\n", commands[step], line);
        if (step == SSL_CERT_LIST) {
            return accept_certificate_entry();
        }
    } else if (step == SIM_QUERY && !strncmp(line, "+CPIN:", 6)) {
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
    u32 now = timer_get_ms();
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
        // MSSLCERTWR's prompt has no terminating newline.
        if (step == CA_WRITE && waiting && !ca_sent && !used && c == '>') {
            ca_prompt = 1;
            continue;
        }
        if (step == CA_WRITE && ca_prompt && !used && c == ' ') {
            continue;
        }
        if (step == CA_READ && waiting) {
            // Match the declared byte count and every PEM byte including CR/LF.
            // A separate terminal OK is still required after the payload.
            if (ca_read_header && ca_read_bytes < sizeof(root_ca_pem) - 1) {
                if (c != (u8)root_ca_pem[ca_read_bytes++]) {
                    finish_probe("ca_read_mismatch");
                    return;
                }
                ca_read_activity = now;
                continue;
            }
            if (!ca_read_header && !drop_line && c == ',' && used >= 12 &&
                !memcmp(line, "+MSSLCERTRD:", 12)) {
                line[used] = 0;
                if (certificate_length(line + 12) != sizeof(root_ca_pem) - 1) {
                    finish_probe("ca_read_length");
                    return;
                }
                ca_read_header = 1;
                ca_read_activity = now;
                used = 0;
                continue;
            }
        }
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
            if (drop_line && step == TLS_IP_OPEN && attempts) {
                puts("[4G] TLS IP literal invalid or overlong line\n");
                record_socket_result(IP_RESULT_CONFLICT);
                if (async_command_ok) {
                    wait_for_ip_uart_quiet();
                }
            } else if (drop_line && waiting && step >= CLOCK_QUERY && step < DONE) {
                finish_probe("diagnostic_line_invalid_or_too_long");
                return;
            }
            used = drop_line = 0;
        } else if ((c < 32 && c != '\t') || c > 126 || used >= sizeof(line) - 1) {
            drop_line = 1;
        } else if (!drop_line) {
            line[used++] = c == '\t' ? ' ' : c;
        }
    }
    if (ip_wait_for_quiet) {
        now = timer_get_ms();
        if (n > 0) {
            ip_last_rx = now;
        }
        if (used || drop_line || now - ip_last_rx < IP_QUIET_MS) {
            if (now - ip_wait_started >= IP_DRAIN_LIMIT_MS) {
                if (!attempts) {
                    finish_probe("tls_ip_rx_busy");
                } else {
                    // The OPEN command ended, but the remaining stream is ambiguous.
                    // Discard its partial line and attempt one CLOSE on the next tick.
                    used = drop_line = ip_wait_for_quiet = 0;
                    close_after_open_failure("tls_ip_rx_busy");
                }
            }
            return;
        }
        ip_wait_for_quiet = 0;
        if (attempts) {
            const char *err = complete_async_result();
            if (err || step == DONE) {
                finish_probe(err);
                return;
            }
        }
    }
    if (step == CA_WRITE && waiting && ca_prompt && !ca_sent) {
        unsigned len = sizeof(root_ca_pem) - 1;
        if (uart_is_send_complete(UART_NUM_1) != 1 ||
            uart_send_bytes(UART_NUM_1, root_ca_pem, len) != len) {
            finish_probe("ca_data_tx_error");
            return;
        }
        ca_sent = 1;
        last_send = now;
        printf("[4G] CA sent PEM bytes=%u\n", len);
        return;
    }
    u32 response_timeout = step == SYNC ? 1000u : 3000u;
    if (step == CA_WRITE || step == CA_READ) {
        response_timeout = 10000;
    }
    if (step == CA_READ && waiting && ca_read_header &&
        now - last_send < 40000 && now - ca_read_activity < response_timeout) {
        return;
    }
    if (waiting && now - last_send < response_timeout) {
        return;
    }
    if (!waiting && is_async_query() && async_command_ok) {
        u32 timeout = step <= DNS_WS_QUERY ? DNS_TIMEOUT_MS : TCP_TIMEOUT_MS;
        if (is_socket_open() && current_socket_id()) {
            // The modem allows up to 300 seconds for TLS in addition to TCP establishment.
            timeout = TLS_OPEN_TIMEOUT_MS;
        }
        if (now - last_send < timeout) {
            return;
        }
        if (is_socket_open()) {
            close_after_open_failure(current_socket_id() ? "tls_timeout" : "tcp_timeout");
        } else {
            const char *reason = current_socket_id() ? "tls_timeout" : "tcp_timeout";
            finish_probe(step <= DNS_WS_QUERY ? "dns_timeout" : reason);
        }
        return;
    }
    if (waiting && (step != SYNC || attempts >= 30)) {
        if (is_socket_open()) {
            printf("[4G] %s open command timed out; connection state unknown\n",
                   current_socket_id() ? "TLS" : "TCP");
        }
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
    if (step == TLS_IP_CLOSE) {
        ip_close_status = "unconfirmed";
    }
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
