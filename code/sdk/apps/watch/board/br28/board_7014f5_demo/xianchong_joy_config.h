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

#endif
