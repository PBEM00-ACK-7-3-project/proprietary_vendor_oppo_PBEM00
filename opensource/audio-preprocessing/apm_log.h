// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <android/log.h>

#define ALOGE(...) ((void)__android_log_print(ANDROID_LOG_ERROR, LOG_TAG, __VA_ARGS__))
#define ALOGW(...) ((void)__android_log_print(ANDROID_LOG_WARN, LOG_TAG, __VA_ARGS__))
#define ALOGI(...) ((void)__android_log_print(ANDROID_LOG_INFO, LOG_TAG, __VA_ARGS__))
#define LOG_ALWAYS_FATAL(...) __android_log_assert(nullptr, LOG_TAG, __VA_ARGS__)
// The condition can have side effects even in a release build.
#define ALOGW_IF(test, ...) do { if (test) ALOGW(__VA_ARGS__); } while (0)
#define ALOGV(...) ((void)0)
