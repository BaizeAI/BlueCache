#include "app_log.h"

#include <stdarg.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <ctype.h>

static int app_log_is_open = 0;
static app_log_level_t app_log_level = APP_LOG_LEVEL_INFO;

static void ensure_app_log_open(void)
{
	if (app_log_is_open == 0) {
		openlog("doca-dma-proxy", LOG_PID | LOG_CONS, LOG_USER);
		app_log_is_open = 1;
	}
}

static app_log_level_t log_level_from_env(void)
{
	const char *env = getenv("DOCA_DMA_PROXY_LOG_LEVEL");
	if (env == NULL)
		return APP_LOG_LEVEL_INFO;

	/* Skip leading whitespace */
	while (*env && isspace((unsigned char)*env))
		env++;

	if (strcasecmp(env, "error") == 0)
		return APP_LOG_LEVEL_ERROR;
	if (strcasecmp(env, "warn") == 0 || strcasecmp(env, "warning") == 0)
		return APP_LOG_LEVEL_WARN;
	if (strcasecmp(env, "info") == 0)
		return APP_LOG_LEVEL_INFO;
	if (strcasecmp(env, "debug") == 0)
		return APP_LOG_LEVEL_DEBUG;
	if (strcasecmp(env, "trace") == 0)
		return APP_LOG_LEVEL_TRACE;
	if (strcasecmp(env, "none") == 0)
		return APP_LOG_LEVEL_ERROR; /* none effectively means error only, but keep enum valid */

	/* Try numeric */
	int val = atoi(env);
	if (val >= (int)APP_LOG_LEVEL_ERROR && val <= (int)APP_LOG_LEVEL_TRACE)
		return (app_log_level_t)val;

	return APP_LOG_LEVEL_INFO;
}

void app_log_set_level(app_log_level_t level)
{
	if (level >= APP_LOG_LEVEL_ERROR && level <= APP_LOG_LEVEL_TRACE)
		app_log_level = level;
}

app_log_level_t app_log_get_level(void)
{
	return app_log_level;
}

void app_log_write(int priority, const char *fmt, ...)
{
	va_list args;
	va_list args_copy;

	if (fmt == NULL)
		return;

	ensure_app_log_open();
	va_start(args, fmt);
	va_copy(args_copy, args);
	vsyslog(priority, fmt, args);
	va_end(args);

	/* Also print to stderr so users see output when running from terminal */
	vfprintf(stderr, fmt, args_copy);
	fprintf(stderr, "\n");
	va_end(args_copy);
}

static void __attribute__((constructor)) app_log_init(void)
{
	app_log_level = log_level_from_env();
}
