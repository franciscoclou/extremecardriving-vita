#ifndef ECD_ANDROID_LOGGER_H
#define ECD_ANDROID_LOGGER_H

/* The Bladeslinger-derived files in src/android/ log through these names;
 * they all go to our log (src/platform/log.c). */

#include "platform/log.h"

#define LOGD(...) LOGV(__VA_ARGS__)
#define bs_log_printf(level, ...) ecd_log_write(level, __FILE__, __LINE__, __VA_ARGS__)
#define bs_log_flush() ecd_log_flush()
#define bs_log_close() ecd_log_flush()

#endif /* ECD_ANDROID_LOGGER_H */
