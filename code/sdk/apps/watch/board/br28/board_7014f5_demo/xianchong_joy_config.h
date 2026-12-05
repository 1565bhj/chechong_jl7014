#ifndef XIANCHONG_JOY_CONFIG_H
#define XIANCHONG_JOY_CONFIG_H

/* Copy xianchong_joy_credentials.example.h to xianchong_joy_credentials.local.h
 * to enable device-side getToken in both Make and Code::Blocks builds. */
#ifdef __has_include
#if __has_include("xianchong_joy_credentials.local.h")
#include "xianchong_joy_credentials.local.h"
#define XC_JOY_DEVICE_AUTH 1
#endif
#endif

#ifndef XC_JOY_DEVICE_AUTH
#define XC_JOY_DEVICE_AUTH 0
#elif !defined(XC_JOY_ACCESS_KEY_ID) || !defined(XC_JOY_ACCESS_KEY_SECRET) || !defined(XC_JOY_BOT_ID)
#error "Local JoyInside header must define the access key ID, secret and bot ID"
#else
typedef char xc_joy_require_credentials[
    sizeof("" XC_JOY_ACCESS_KEY_ID) > 1 && sizeof("" XC_JOY_ACCESS_KEY_SECRET) > 1 &&
    sizeof("" XC_JOY_BOT_ID) > 1 ? 1 : -1];
#endif

/* Set to 0 to replay the fixed-question integration test on a configured board. */
#ifndef XC_JOY_LIVE_MIC
#define XC_JOY_LIVE_MIC XC_JOY_DEVICE_AUTH
#endif
#if XC_JOY_LIVE_MIC && !XC_JOY_DEVICE_AUTH
#error "Live microphone dialogue requires JoyInside device credentials"
#endif

/* Set to 0 to keep the six-second, manually ended microphone test. */
#ifndef XC_JOY_DUPLEX
#define XC_JOY_DUPLEX XC_JOY_LIVE_MIC
#endif
#if XC_JOY_DUPLEX && !XC_JOY_LIVE_MIC
#error "Duplex dialogue requires a live microphone"
#endif

#endif
