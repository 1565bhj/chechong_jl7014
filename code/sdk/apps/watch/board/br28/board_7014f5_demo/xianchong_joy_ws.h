#ifndef XIANCHONG_JOY_WS_H
#define XIANCHONG_JOY_WS_H

/* The ML307Y transport copies outgoing bytes before returning (0 on success).
 * Call from one task, on a verified TLS connection to ws.joyinside.com.
 * No audio is sent. A successful feed queues a masked normal close frame. */
int xc_ws_start(const char *bot_id, const char *token,
                int (*queue_tx)(const unsigned char *, unsigned));
int xc_ws_feed(const unsigned char *data, unsigned len); /* -1 error, 0 waiting, 1 complete */
const char *xc_ws_error(void);
void xc_ws_free(void);

#endif
