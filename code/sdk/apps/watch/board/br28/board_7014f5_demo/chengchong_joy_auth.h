#ifndef CHENGCHONG_JOY_AUTH_H
#define CHENGCHONG_JOY_AUTH_H

/* Call on a verified TLS connection to api.joyinside.com. queue_tx copies
 * the entire request synchronously, returning zero on success. */
int cc_auth_start(const char *access_key, const char *secret_key, const char *bot,
                  const char *timestamp_ms, int (*queue_tx)(const unsigned char *, unsigned));
/* -1 = failed, 0 = pending, 1 = complete. eof is only for an orderly close. */
int cc_auth_feed(const unsigned char *data, unsigned len);
int cc_auth_eof(void);
const char *cc_auth_error(void);
/* Valid after completion until free/start. Copy into the WSS request first. */
const char *cc_auth_token(void);
void cc_auth_free(void);

#endif
