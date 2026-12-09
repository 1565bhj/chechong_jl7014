#ifndef CHENGCHONG_JOY_CONFIG_H
#define CHENGCHONG_JOY_CONFIG_H

/* Copy chengchong_joy_credentials.example.h to chengchong_joy_credentials.local.h
 * to enable device-side getToken in both Make and Code::Blocks builds. */
#ifdef __has_include
#if __has_include("chengchong_joy_credentials.local.h")
#include "chengchong_joy_credentials.local.h"
#define CC_JOY_DEVICE_AUTH 1
#endif
#endif

#ifndef CC_JOY_DEVICE_AUTH
#define CC_JOY_DEVICE_AUTH 0
#elif !defined(CC_JOY_ACCESS_KEY_ID) || !defined(CC_JOY_ACCESS_KEY_SECRET) || !defined(CC_JOY_BOT_ID)
#error "Local JoyInside header must define the access key ID, secret and bot ID"
#else
typedef char cc_joy_require_credentials[
    sizeof("" CC_JOY_ACCESS_KEY_ID) > 1 && sizeof("" CC_JOY_ACCESS_KEY_SECRET) > 1 &&
    sizeof("" CC_JOY_BOT_ID) > 1 ? 1 : -1];
#endif

/* Set to 0 to replay the fixed-question integration test on a configured board. */
#ifndef CC_JOY_LIVE_MIC
#define CC_JOY_LIVE_MIC CC_JOY_DEVICE_AUTH
#endif
#if CC_JOY_LIVE_MIC && !CC_JOY_DEVICE_AUTH
#error "Live microphone dialogue requires JoyInside device credentials"
#endif

/* Set to 0 to keep the six-second, manually ended microphone test. */
#ifndef CC_JOY_DUPLEX
#define CC_JOY_DUPLEX CC_JOY_LIVE_MIC
#endif
#if CC_JOY_DUPLEX && !CC_JOY_LIVE_MIC
#error "Duplex dialogue requires a live microphone"
#endif

#endif
