#ifndef __XYSDK_STREAM_PLAY_H__
#define __XYSDK_STREAM_PLAY_H__


typedef unsigned int uint32_t;
int xy_stream_play_start(char *url, uint32_t play_size, uint32_t offset);
int xy_stream_play_stop(void);
int xy_stream_play_pause(void);
int xy_stream_play_resume(void);
int xy_stream_play_init(stream_play_status_cb status_cb);
int xy_stream_play_destory(void);

#endif