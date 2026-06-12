#ifndef APP_LOG_H
#define APP_LOG_H

#include <syslog.h>

#define DOCA_DMA_PROXY_VERSION "v0.7"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
	APP_LOG_LEVEL_ERROR = 0,
	APP_LOG_LEVEL_WARN  = 1,
	APP_LOG_LEVEL_INFO  = 2,
	APP_LOG_LEVEL_DEBUG = 3,
	APP_LOG_LEVEL_TRACE = 4,
} app_log_level_t;

void app_log_set_level(app_log_level_t level);
app_log_level_t app_log_get_level(void);
void app_log_write(int priority, const char *fmt, ...);

#ifdef __cplusplus
}
#endif

#define APP_LOG_ERROR(...) \
	do { if (app_log_get_level() >= APP_LOG_LEVEL_ERROR) app_log_write(LOG_ERR, __VA_ARGS__); } while (0)
#define APP_LOG_WARN(...) \
	do { if (app_log_get_level() >= APP_LOG_LEVEL_WARN) app_log_write(LOG_WARNING, __VA_ARGS__); } while (0)
#define APP_LOG_INFO(...) \
	do { if (app_log_get_level() >= APP_LOG_LEVEL_INFO) app_log_write(LOG_INFO, __VA_ARGS__); } while (0)
#define APP_LOG_DEBUG(...) \
	do { if (app_log_get_level() >= APP_LOG_LEVEL_DEBUG) app_log_write(LOG_DEBUG, __VA_ARGS__); } while (0)
#define APP_LOG_TRACE(...) \
	do { if (app_log_get_level() >= APP_LOG_LEVEL_TRACE) app_log_write(LOG_DEBUG, __VA_ARGS__); } while (0)

#endif
