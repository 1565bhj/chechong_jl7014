#include "app_config.h"
#ifdef CONFIG_BOARD_XIANCHONG
#include "system/includes.h"
#include "system/user_cfg.h"
#include "mbedtls/base64.h"
#include "mbedtls/sha1.h"
#include "cJSON.h"
#include "xianchong_joy_ws.h"

enum { WAIT_HTTP, WAIT_DEFAULT, WAIT_UPDATE, COMPLETE };
enum { MESSAGE_MAX = 4096, REQUEST_MAX = 3072, CONTROL_MAX = 125 };
struct joy_ws {
    int (*send)(const unsigned char *, unsigned);
    char request_id[37], expected_accept[29];
    unsigned char head[4], control[8 + CONTROL_MAX]; /* reserve outgoing framing for ping replies */
    unsigned head_used, frame_size, received, message_size;
    unsigned char fin, opcode, fragmented, stage;
    char message[MESSAGE_MAX + 1];
};
static struct joy_ws *ws;
static const char *failure;

static int fail(const char *reason)
{
    failure = reason;
    return -1;
}

const char *xc_ws_error(void)
{
    return failure ? failure : "none";
}

void xc_ws_free(void)
{
    if (ws) {
        free(ws);
        ws = NULL;
    }
}

static void uuid_v4(char out[37])
{
    static const char hex[] = "0123456789abcdef";
    unsigned char bytes[16];
    get_random_number(bytes, sizeof(bytes));
    bytes[6] = (bytes[6] & 15) | 64;
    bytes[8] = (bytes[8] & 63) | 128;
    for (unsigned i = 0; i < sizeof(bytes); ++i) {
        if (i == 4 || i == 6 || i == 8 || i == 10) {
            *out++ = '-';
        }
        *out++ = hex[bytes[i] >> 4];
        *out++ = hex[bytes[i] & 15];
    }
    *out = 0;
}

static int challenge(char key[25])
{
    static const char guid[] = "258EAFA5-E914-47DA-95CA-C5AB0DC85B11";
    unsigned char nonce[16], digest[20], joined[24 + sizeof(guid) - 1];
    size_t n;
    get_random_number(nonce, sizeof(nonce));
    if (mbedtls_base64_encode((unsigned char *)key, 25, &n, nonce, sizeof(nonce)) || n != 24) {
        return -1;
    }
    key[n] = 0;
    memcpy(joined, key, 24);
    memcpy(joined + 24, guid, sizeof(guid) - 1);
    if (mbedtls_sha1_ret(joined, sizeof(joined), digest) ||
        mbedtls_base64_encode((unsigned char *)ws->expected_accept, sizeof(ws->expected_accept),
                              &n, digest, sizeof(digest)) || n != 28) {
        return -1;
    }
    ws->expected_accept[n] = 0;
    return 0;
}

static int make_request(const char *bot, const char *token)
{
    static const char hex[] = "0123456789ABCDEF";
    /* Use the tail of the heap buffer as scratch while building the request. */
    char *escaped_bot = ws->message + REQUEST_MAX;
    char *key = escaped_bot + 3 * 128 + 1;
    char *session = key + 25;
    char *user = session + 37;
    unsigned n = 0;
    if (!bot || !bot[0] || strlen(bot) > 128 || !token || !token[0]) {
        return fail("credentials");
    }
    for (const unsigned char *p = (const unsigned char *)token; *p; ++p) {
        if (*p <= 32 || *p >= 127) {
            return fail("credentials");
        }
    }
    for (const unsigned char *p = (const unsigned char *)bot; *p; ++p) {
        if ((*p >= 'a' && *p <= 'z') || (*p >= 'A' && *p <= 'Z') ||
            (*p >= '0' && *p <= '9') || strchr("-._~", *p)) {
            escaped_bot[n++] = *p;
        } else {
            escaped_bot[n++] = '%';
            escaped_bot[n++] = hex[*p >> 4];
            escaped_bot[n++] = hex[*p & 15];
        }
    }
    escaped_bot[n] = 0;
    uuid_v4(ws->request_id);
    uuid_v4(session);
    uuid_v4(user);
    if (challenge(key)) {
        return fail("handshake_key");
    }
    int len = snprintf(ws->message, REQUEST_MAX,
        "GET /soulmate/voiceChat/v1?botId=%s&sessionId=%s_%s&requestId=%s&uid=%s&needManualCall=true HTTP/1.1\r\n"
        "Host: ws.joyinside.com\r\nUpgrade: websocket\r\nConnection: Upgrade\r\n"
        "Sec-WebSocket-Key: %s\r\nSec-WebSocket-Version: 13\r\nAuthorization: Bearer %s\r\n\r\n",
        escaped_bot, escaped_bot, session, ws->request_id, user, key, token);
    if (len <= 0 || len >= REQUEST_MAX) {
        memset(ws->message, 0, REQUEST_MAX);
        return fail("request_size");
    }
    int rc = ws->send((unsigned char *)ws->message, len);
    memset(ws->message, 0, len);
    return rc ? fail("tx_queue") : 0;
}

int xc_ws_start(const char *bot_id, const char *token, int (*queue_tx)(const unsigned char *, unsigned))
{
    xc_ws_free();
    failure = NULL;
    ws = zalloc(sizeof(*ws));
    if (!ws) {
        return fail("no_memory");
    }
    if (!queue_tx) {
        return fail("tx_callback");
    }
    ws->send = queue_tx;
    return make_request(bot_id, token);
}

static int ascii_equal(const char *s, unsigned len, const char *lower)
{
    if (strlen(lower) != len) {
        return 0;
    }
    for (unsigned i = 0; i < len; ++i) {
        char c = s[i];
        if (c >= 'A' && c <= 'Z') {
            c += 'a' - 'A';
        }
        if (c != lower[i]) {
            return 0;
        }
    }
    return 1;
}

static int has_token(const char *s, const char *name)
{
    while (*s) {
        while (*s == ' ' || *s == '\t' || *s == ',') {
            ++s;
        }
        const char *start = s;
        while (*s && *s != ',') {
            ++s;
        }
        const char *end = s;
        while (end > start && (end[-1] == ' ' || end[-1] == '\t')) {
            --end;
        }
        if (ascii_equal(start, end - start, name)) {
            return 1;
        }
    }
    return 0;
}

static int accept_http(void)
{
    char *s = ws->message;
    if (strncmp(s, "HTTP/1.1 ", 9) || s[9] < '1' || s[9] > '5' ||
        s[10] < '0' || s[10] > '9' || s[11] < '0' || s[11] > '9' ||
        (s[12] != ' ' && s[12] != '\r')) {
        return fail("http_status");
    }
    unsigned status = (s[9] - '0') * 100 + (s[10] - '0') * 10 + s[11] - '0';
    if (status != 101) {
        printf("[JD-WS] HTTP rejected status=%u\n", status);
        return fail("http_status");
    }
    int upgrade = 0, connection = 0, accept = 0;
    s = strstr(s, "\r\n") + 2;
    while (*s != '\r') {
        char *end = strstr(s, "\r\n");
        if (!end) {
            return fail("http_headers");
        }
        *end = 0;
        char *value = strchr(s, ':');
        if (!value || value == s) {
            return fail("http_headers");
        }
        unsigned key_len = value++ - s;
        while (*value == ' ' || *value == '\t') {
            ++value;
        }
        char *tail = end;
        while (tail > value && (tail[-1] == ' ' || tail[-1] == '\t')) {
            *--tail = 0;
        }
        if (ascii_equal(s, key_len, "upgrade")) {
            upgrade |= has_token(value, "websocket");
        } else if (ascii_equal(s, key_len, "connection")) {
            connection |= has_token(value, "upgrade");
        } else if (ascii_equal(s, key_len, "sec-websocket-accept")) {
            if (accept || strcmp(value, ws->expected_accept)) {
                return fail("http_accept");
            }
            accept = 1;
        } else if (ascii_equal(s, key_len, "sec-websocket-extensions") ||
                   ascii_equal(s, key_len, "sec-websocket-protocol")) {
            return fail("http_unsupported_extension");
        }
        s = end + 2;
    }
    if (!upgrade || !connection || !accept) {
        return fail("http_upgrade");
    }
    ws->message_size = 0;
    ws->stage = WAIT_DEFAULT;
    puts("[JD-WS] HTTP 101\n");
    return 0;
}

/* Put payload first at byte 8 so text and control frames share one mask writer. */
static int send_frame(unsigned opcode, unsigned char *buf, unsigned size)
{
    unsigned start = size < 126 ? 2 : 0;
    unsigned char *h = buf + start;
    h[0] = 0x80 | opcode;
    if (size < 126) {
        h[1] = 0x80 | size;
    } else {
        h[1] = 0xfe;
        h[2] = size >> 8;
        h[3] = size;
    }
    get_random_number(buf + 4, 4);
    for (unsigned i = 0; i < size; ++i) {
        buf[8 + i] ^= buf[4 + (i & 3)];
    }
    return ws->send(h, 8 + size - start) ? fail("tx_queue") : 0;
}

static int send_update(void)
{
    char mid[37];
    uuid_v4(mid);
    /* The received JSON tree owns its strings; its input buffer is free for TX. */
    unsigned char *buf = (unsigned char *)ws->message;
    int n = snprintf((char *)buf + 8, MESSAGE_MAX - 8,
        "{\"mid\":\"%s\",\"contentType\":\"EVENT\",\"content\":{\"eventType\":\"CLIENT_VOICE_CHAT_UPDATE\","
        "\"eventData\":{\"audio\":{\"binary\":true,\"input\":{\"codec\":\"opus\",\"sampleRate\":\"16000\"},"
        "\"output\":{\"codec\":\"opus\",\"sampleRate\":\"16000\",\"frameSizeMs\":\"20\",\"enableOpusCbr\":true}}}}}", mid);
    if (n <= 0 || n >= MESSAGE_MAX - 8) {
        return fail("update_size");
    }
    return send_frame(1, buf, n);
}

#define FIELD cJSON_GetObjectItemCaseSensitive

static int string_eq(const cJSON *field, const char *expected)
{
    return cJSON_IsString(field) && !strcmp(field->valuestring, expected);
}

static int number_eq(const cJSON *field, const char *text, int value)
{
    return string_eq(field, text) || (cJSON_IsNumber(field) && field->valuedouble == value);
}

static int opus_direction(const cJSON *audio, const char *direction)
{
    const cJSON *fmt = FIELD(audio, direction);
    const cJSON *binary = FIELD(fmt, "binary");
    return string_eq(FIELD(fmt, "codec"), "opus") && number_eq(FIELD(fmt, "sampleRate"), "16000", 16000) &&
           cJSON_IsTrue(binary ? binary : FIELD(audio, "binary"));
}

static int event(const cJSON *root)
{
    const cJSON *code = FIELD(root, "code");
    if (!cJSON_IsNumber(code) || code->valuedouble != 200) {
        if (cJSON_IsNumber(code)) {
            printf("[JD-WS] event rejected code=%d\n", code->valueint);
        }
        return fail("event_code");
    }
    if (!string_eq(FIELD(root, "contentType"), "EVENT")) {
        return 0;
    }
    const cJSON *content = FIELD(root, "content");
    const cJSON *kind = FIELD(content, "eventType");
    if (string_eq(kind, "REPEAT_CLIENT_SESSION")) {
        return fail("repeat_session");
    }
    int defaults = string_eq(kind, "CFG_BOT_EVENT");
    int updated = string_eq(kind, "SERVER_VOICE_CHAT_UPDATED");
    if (!defaults && !updated) {
        return 0;
    }
    if (!string_eq(FIELD(root, "requestId"), ws->request_id)) {
        return fail("request_id");
    }
    const cJSON *data = FIELD(content, "eventData");
    if (!cJSON_IsObject(data) || (defaults && ws->stage != WAIT_DEFAULT) ||
        (updated && ws->stage != WAIT_UPDATE)) {
        return fail("event_order");
    }
    if (defaults) {
        puts("[JD-WS] CFG_BOT_EVENT code=200\n");
        if (send_update()) {
            return -1;
        }
        ws->stage = WAIT_UPDATE;
        return 0;
    }
    const cJSON *audio = FIELD(data, "audio");
    const cJSON *out = FIELD(audio, "output");
    if (!opus_direction(audio, "input") || !opus_direction(audio, "output") ||
        !number_eq(FIELD(out, "frameSizeMs"), "20", 20) || !cJSON_IsTrue(FIELD(out, "enableOpusCbr"))) {
        return fail("opus_configuration");
    }
    unsigned char close[10] = {0};
    close[8] = 3;
    close[9] = 232; /* 1000, normal closure */
    if (send_frame(8, close, 2)) {
        return -1;
    }
    ws->stage = COMPLETE;
    puts("[JD-WS] PASS SERVER_VOICE_CHAT_UPDATED code=200 input=opus/16000 output=opus/16000 frame_ms=20 cbr=true binary=true\n");
    return 1;
}

/* Bound cJSON's recursive parse and delete depth on the application task stack. */
static int parse_event(void)
{
    int depth = 0, quoted = 0;
    for (unsigned i = 0; i < ws->message_size; ++i) {
        char c = ws->message[i];
        if (quoted && c == '\\') {
            ++i;
        } else if (c == '"') {
            quoted = !quoted;
        } else if (!quoted && (c == '{' || c == '[')) {
            if (++depth > 12) {
                return fail("json_depth");
            }
        } else if (!quoted && (c == '}' || c == ']')) {
            if (--depth < 0) {
                return fail("json");
            }
        }
    }
    ws->message[ws->message_size] = 0;
    cJSON *root = cJSON_ParseWithLengthOpts(ws->message, ws->message_size + 1, NULL, 1);
    if (!root) {
        return fail("json");
    }
    int rc = event(root);
    cJSON_Delete(root);
    return rc;
}

static int finish_frame(void)
{
    switch (ws->opcode) {
    case 1:
    case 0:
        ws->fragmented = !ws->fin;
        if (ws->fin) {
            int rc = parse_event();
            ws->message_size = 0;
            return rc;
        }
        break;
    case 8:
        if (ws->frame_size >= 2) {
            printf("[JD-WS] peer close code=%u\n", ws->control[8] * 256u + ws->control[9]);
        }
        return fail("peer_close");
    case 9:
        return send_frame(10, ws->control, ws->frame_size);
    }
    return 0;
}

static int frame_byte(unsigned char byte)
{
    if (ws->head_used < 2 ||
        (ws->head_used < 4 && (ws->head[1] & 127) == 126)) {
        ws->head[ws->head_used++] = byte;
        if (ws->head_used == 1) {
            return 0;
        }
        unsigned first = ws->head[0], length = ws->head[1];
        ws->fin = first >> 7;
        ws->opcode = first & 15;
        if ((first & 0x70) || (length & 0x80) || length == 127) {
            return fail("frame_header");
        }
        if (length == 126 && ws->head_used < 4) {
            return 0;
        }
        ws->frame_size = length == 126 ? ws->head[2] * 256u + ws->head[3] : length;
        if (length == 126 && ws->frame_size < 126) {
            return fail("frame_length");
        }
        if (ws->opcode >= 8) {
            if (ws->opcode > 10 || !ws->fin || ws->frame_size > CONTROL_MAX ||
                (ws->opcode == 8 && ws->frame_size == 1)) {
                return fail("control_frame");
            }
        } else if ((ws->opcode != 1 && ws->opcode != 0) ||
                   (ws->opcode == 0) != ws->fragmented ||
                   ws->frame_size > MESSAGE_MAX - ws->message_size) {
            return fail("data_frame");
        }
        ws->received = 0;
        if (ws->frame_size) {
            return 0;
        }
    } else {
        if (ws->opcode < 8) {
            if (!byte) {
                return fail("json");
            }
            ws->message[ws->message_size++] = byte;
        } else {
            ws->control[8 + ws->received] = byte;
        }
        if (++ws->received < ws->frame_size) {
            return 0;
        }
    }
    ws->head_used = 0;
    return finish_frame();
}

int xc_ws_feed(const unsigned char *data, unsigned len)
{
    if (!ws || failure || (!data && len)) {
        return -1;
    }
    if (ws->stage == COMPLETE) {
        return 1;
    }
    for (unsigned i = 0; i < len; ++i) {
        if (ws->stage == WAIT_HTTP) {
            unsigned char c = data[i];
            if (ws->message_size == MESSAGE_MAX || !c) {
                return fail("http_headers");
            }
            ws->message[ws->message_size++] = c;
            if (ws->message_size >= 4 && !memcmp(ws->message + ws->message_size - 4, "\r\n\r\n", 4)) {
                ws->message[ws->message_size] = 0;
                if (accept_http()) {
                    return -1;
                }
            }
        } else {
            int rc = frame_byte(data[i]);
            if (rc) {
                return rc;
            }
        }
    }
    return 0;
}
#endif
