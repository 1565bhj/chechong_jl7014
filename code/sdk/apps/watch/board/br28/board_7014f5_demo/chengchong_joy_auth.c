#include "app_config.h"
#ifdef CONFIG_BOARD_CHENGCHONG
#include "system/includes.h"
#include "system/user_cfg.h"
#include "mbedtls/md.h"
#include "cJSON.h"
#include "chengchong_joy_auth.h"

enum { AUTH_STATUS, AUTH_HEADERS, AUTH_FIXED_BODY, AUTH_CLOSE_BODY, AUTH_CHUNK_SIZE, AUTH_CHUNK_DATA,
       AUTH_CHUNK_CR, AUTH_CHUNK_LF, AUTH_TRAILERS, AUTH_COMPLETE };
enum { BODY_MAX = 8192, LINE_MAX_BYTES = 1024, HEADER_MAX = 8192 };
struct auth_response {
    unsigned stage, line_size, header_bytes, body_size, remaining;
    unsigned char has_length, chunked, saw_cr;
    char line[LINE_MAX_BYTES + 1], body[BODY_MAX + 1];
};
static struct auth_response *auth;
static const char *failure;

static int fail(const char *reason)
{
    failure = reason;
    return -1;
}

const char *cc_auth_error(void)
{
    return failure ? failure : "none";
}

void cc_auth_free(void)
{
    if (auth) {
        /* Keep neither the access token nor the server's refresh token in the heap. */
        volatile unsigned char *p = (volatile unsigned char *)auth;
        for (unsigned n = 0; n < sizeof(*auth); ++n) {
            p[n] = 0;
        }
        free(auth);
        auth = NULL;
    }
}

const char *cc_auth_token(void)
{
    return auth && !failure && auth->stage == AUTH_COMPLETE ? auth->body : NULL;
}

static void hex_encode(char *out, const unsigned char *bytes, unsigned len)
{
    static const char hex[] = "0123456789abcdef";
    for (unsigned i = 0; i < len; ++i) {
        *out++ = hex[bytes[i] >> 4];
        *out++ = hex[bytes[i] & 15];
    }
    *out = 0;
}

static int sign_request(const char *key, const char *secret, const char *timestamp,
                        const char *nonce, char signature[33])
{
    unsigned char digest[16];
    int n = snprintf(auth->body, sizeof(auth->body),
                     "accesskeyid=%s&accessnonce=%s&accesstimestamp=%s&accessversion=V2",
                     key, nonce, timestamp);
    const mbedtls_md_info_t *md = mbedtls_md_info_from_type(MBEDTLS_MD_MD5);
    if (n <= 0 || (unsigned)n >= sizeof(auth->body) || !md ||
        mbedtls_md_hmac(md, (const unsigned char *)secret, strlen(secret),
                        (const unsigned char *)auth->body, n, digest)) {
        return fail("signature");
    }
    hex_encode(signature, digest, sizeof(digest));
    return 0;
}

int cc_auth_start(const char *key, const char *secret, const char *bot, const char *timestamp,
                  int (*queue_tx)(const unsigned char *, unsigned))
{
    cc_auth_free();
    failure = NULL;
    if (!key || !*key || !secret || !*secret || !bot || !*bot || !queue_tx ||
        strlen(key) > 256 || strlen(bot) > 128) {
        return fail("credentials");
    }
    if (!timestamp || strlen(timestamp) != 13) {
        return fail("timestamp");
    }
    for (unsigned i = 0; i < 13; ++i) {
        if (timestamp[i] < '0' || timestamp[i] > '9') {
            return fail("timestamp");
        }
    }
    auth = zalloc(sizeof(*auth));
    if (!auth) {
        return fail("no_memory");
    }
    unsigned char bytes[16];
    char nonce[33], signature[33];
    get_random_number(bytes, sizeof(bytes));
    bytes[6] = (bytes[6] & 15) | 64;
    bytes[8] = (bytes[8] & 63) | 128;
    hex_encode(nonce, bytes, sizeof(bytes));
    if (sign_request(key, secret, timestamp, nonce, signature)) {
        return -1;
    }
    /* Escape JSON string fields using the same library used for responses. */
    cJSON *body = cJSON_CreateObject();
    int ok = body && cJSON_AddStringToObject(body, "accessVersion", "V2") &&
             cJSON_AddStringToObject(body, "accessTimestamp", timestamp) &&
             cJSON_AddStringToObject(body, "accessNonce", nonce) &&
             cJSON_AddStringToObject(body, "accessKeyId", key) &&
             cJSON_AddStringToObject(body, "accessSign", signature) &&
             cJSON_AddStringToObject(body, "botId", bot) &&
             cJSON_PrintPreallocated(body, auth->body, sizeof(auth->body), 0);
    cJSON_Delete(body);
    if (!ok) {
        return fail("request_json");
    }
    unsigned size = strlen(auth->body);
    int n = snprintf(auth->line, sizeof(auth->line),
                     "POST /auth/getToken HTTP/1.1\r\nHost: api.joyinside.com\r\n"
                     "Content-Type: application/json\r\nConnection: close\r\nContent-Length: %u\r\n\r\n", size);
    if (n <= 0 || (unsigned)n >= sizeof(auth->line) || n + size > BODY_MAX) {
        return fail("request_size");
    }
    memmove(auth->body + n, auth->body, size);
    memcpy(auth->body, auth->line, n);
    int rc = queue_tx((const unsigned char *)auth->body, n + size);
    memset(auth->body, 0, n + size);
    return rc ? fail("tx_queue") : 0;
}

static int finish_json(void)
{
    /* Bound recursion of cJSON's parser and destructor on the embedded task. */
    unsigned depth = 0;
    int quoted = 0;
    for (unsigned i = 0; i < auth->body_size; ++i) {
        char ch = auth->body[i];
        if (quoted && ch == '\\') {
            ++i;
        } else if (ch == '"') {
            quoted = !quoted;
        } else if (!quoted && (ch == '{' || ch == '[')) {
            if (++depth > 12) {
                return fail("token_json_depth");
            }
        } else if (!quoted && (ch == '}' || ch == ']')) {
            if (!depth) {
                return fail("token_json");
            }
            --depth;
        }
    }
    auth->body[auth->body_size] = 0;
    cJSON *root = cJSON_ParseWithLengthOpts(auth->body, auth->body_size + 1, NULL, 1);
    cJSON *code = cJSON_GetObjectItemCaseSensitive(root, "code");
    cJSON *access = cJSON_GetObjectItemCaseSensitive(root, "accessToken");
    cJSON *ttl = cJSON_GetObjectItemCaseSensitive(root, "expireIn");
    const char *error = NULL;
    if (!cJSON_IsObject(root) || !cJSON_IsNumber(code) || code->valuedouble != code->valueint) {
        error = "token_json";
    } else if (code->valueint != 0) {
        printf("[JD-AUTH] rejected code=%d\n", code->valueint);
        error = "business_code";
    } else if (!cJSON_IsString(access) || !*access->valuestring || !cJSON_IsNumber(ttl) ||
               ttl->valueint <= 0 || ttl->valuedouble != ttl->valueint) {
        error = "token_fields";
    } else {
        for (const unsigned char *p = (unsigned char *)access->valuestring; *p; ++p) {
            if (*p < 33 || *p > 126) {
                error = "token_format";
                break;
            }
        }
        if (!error) {
            /* cJSON owns the extracted string separately from the input buffer. */
            memset(auth->body, 0, auth->body_size);
            strcpy(auth->body, access->valuestring);
            auth->stage = AUTH_COMPLETE;
            printf("[JD-AUTH] PASS code=0 expireIn=%d\n", ttl->valueint);
        }
    }
    cJSON_Delete(root);
    return error ? fail(error) : 1;
}

static int equals_ci(const char *s, const char *lower)
{
    while (*s && *lower) {
        char c = *s++;
        if (c >= 'A' && c <= 'Z') {
            c += 'a' - 'A';
        }
        if (c != *lower++) {
            return 0;
        }
    }
    return *s == *lower;
}

static int bounded_length(const char *s, unsigned base, unsigned *result)
{
    if (!*s) {
        return -1;
    }
    unsigned n = 0;
    while (*s) {
        char c = *s++;
        unsigned digit = c >= '0' && c <= '9' ? c - '0' :
                         c >= 'a' && c <= 'f' ? c - 'a' + 10 :
                         c >= 'A' && c <= 'F' ? c - 'A' + 10 : 16;
        if (digit >= base || n > (BODY_MAX - digit) / base) {
            return -1;
        }
        n = n * base + digit;
    }
    *result = n;
    return 0;
}

static int end_line(void)
{
    char *s = auth->line;
    if (auth->stage == AUTH_STATUS) {
        if (auth->line_size < 12 || (strncmp(s, "HTTP/1.1 ", 9) && strncmp(s, "HTTP/1.0 ", 9)) ||
            s[9] < '1' || s[9] > '5' || s[10] < '0' || s[10] > '9' || s[11] < '0' || s[11] > '9' ||
            (s[12] && s[12] != ' ')) {
            return fail("http_status");
        }
        int status = (s[9] - '0') * 100 + (s[10] - '0') * 10 + s[11] - '0';
        printf("[JD-AUTH] HTTP %d\n", status);
        if (status != 200) {
            return fail("http_status");
        }
        auth->stage = AUTH_HEADERS;
        return 0;
    }
    if (auth->stage == AUTH_CHUNK_SIZE) {
        char *extension = strchr(s, ';');
        if (extension) {
            *extension = 0;
        }
        if (bounded_length(s, 16, &auth->remaining) || auth->remaining > BODY_MAX - auth->body_size) {
            return fail("chunk_size");
        }
        auth->stage = auth->remaining ? AUTH_CHUNK_DATA : AUTH_TRAILERS;
        return 0;
    }
    if (!*s) {
        if (auth->stage == AUTH_TRAILERS) {
            return finish_json();
        }
        auth->stage = auth->chunked ? AUTH_CHUNK_SIZE : auth->has_length ? AUTH_FIXED_BODY : AUTH_CLOSE_BODY;
        return auth->stage == AUTH_FIXED_BODY && !auth->remaining ? fail("empty_body") : 0;
    }
    char *value = strchr(s, ':');
    if (!value || value == s || s[0] == ' ' || s[0] == '\t' || value[-1] == ' ' || value[-1] == '\t') {
        return fail("http_header");
    }
    *value++ = 0;
    while (*value == ' ' || *value == '\t') {
        ++value;
    }
    char *end = value + strlen(value);
    while (end > value && (end[-1] == ' ' || end[-1] == '\t')) {
        *--end = 0;
    }
    if (equals_ci(s, "content-length")) {
        if (auth->stage == AUTH_TRAILERS || auth->chunked || auth->has_length ||
            bounded_length(value, 10, &auth->remaining)) {
            return fail("content_length");
        }
        auth->has_length = 1;
    } else if (equals_ci(s, "transfer-encoding")) {
        if (auth->stage == AUTH_TRAILERS || auth->chunked || auth->has_length || !equals_ci(value, "chunked")) {
            return fail("transfer_encoding");
        }
        auth->chunked = 1;
    } else if (equals_ci(s, "content-encoding") && !equals_ci(value, "identity")) {
        return fail("content_encoding");
    }
    return 0;
}

int cc_auth_feed(const unsigned char *data, unsigned len)
{
    if (!auth || failure || (!data && len)) {
        return -1;
    }
    for (unsigned i = 0; i < len; ++i) {
        unsigned char c = data[i];
        if (auth->stage == AUTH_COMPLETE) {
            return fail("extra_data");
        }
        if (auth->stage == AUTH_CHUNK_CR || auth->stage == AUTH_CHUNK_LF) {
            if (c != (auth->stage == AUTH_CHUNK_CR ? '\r' : '\n')) {
                return fail("chunk_ending");
            }
            auth->stage = c == '\r' ? AUTH_CHUNK_LF : AUTH_CHUNK_SIZE;
        } else if (auth->stage == AUTH_CHUNK_DATA || auth->stage == AUTH_FIXED_BODY || auth->stage == AUTH_CLOSE_BODY) {
            if (!c || auth->body_size >= BODY_MAX) {
                return fail("token_body");
            }
            auth->body[auth->body_size++] = c;
            if (auth->stage != AUTH_CLOSE_BODY && !--auth->remaining) {
                if (auth->stage == AUTH_CHUNK_DATA) {
                    auth->stage = AUTH_CHUNK_CR;
                } else if (finish_json() < 0) {
                    return -1;
                }
            }
        } else {
            if (auth->stage != AUTH_CHUNK_SIZE && ++auth->header_bytes > HEADER_MAX) {
                return fail("headers_size");
            }
            if (auth->saw_cr) {
                if (c != '\n') {
                    return fail("line_ending");
                }
                auth->line[auth->line_size] = 0;
                if (end_line() < 0) {
                    return -1;
                }
                auth->line_size = auth->saw_cr = 0;
            } else if (c == '\r') {
                auth->saw_cr = 1;
            } else if ((c < 32 && c != '\t') || auth->line_size >= LINE_MAX_BYTES) {
                return fail("http_line");
            } else {
                auth->line[auth->line_size++] = c;
            }
        }
    }
    return auth->stage == AUTH_COMPLETE;
}

int cc_auth_eof(void)
{
    if (!auth || failure) {
        return -1;
    }
    if (auth->stage == AUTH_COMPLETE) {
        return 1;
    }
    return auth->stage == AUTH_CLOSE_BODY ? finish_json() : fail("incomplete_response");
}
#endif
