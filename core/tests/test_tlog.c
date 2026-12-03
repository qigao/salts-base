#include <core/tlog.h>
#include <file/fs.h>
#include "tinytest.h"
#include <stdbool.h>
#include <stdint.h>
#include <atomic/atomic.h>
#include <string.h>
#include <threads/threads.h>

static int callback_count = 0;
static vstr callback_file = {NULL, 0};
static int callback_line = 0;
static char callback_message[256];
static void *callback_user_data = NULL;
static int custom_write_count = 0;
static int custom_flush_count = 0;
static int custom_destroy_count = 0;
static atomic_int blocking_callback_entered;
static atomic_int blocking_callback_release;

static size_t g_captured_len = 0;
static void capture_len_callback(const log_entry_t *entry, void *user_data) {
  (void)user_data;
  g_captured_len = entry->message.len;
  callback_count++;
}

static log_sink_t *make_write_sink(sink_custom_write_fn cb, void *user_data) {
  sink_custom_opts_t opts = {.write = cb, .user_data = user_data};
  return sink_custom_create(&opts);
}

typedef struct {
  tlog_t *logger;
  int burst_count;
} reentrant_sink_ctx_t;

static void reentrant_sink_callback(const log_entry_t *entry, void *user_data) {
  reentrant_sink_ctx_t *ctx = (reentrant_sink_ctx_t *)user_data;
  if (!ctx || !ctx->logger) return;
  if (entry->component.len == 7 && memcmp(entry->component.data, "trigger", 7) == 0) {
    for (int i = 0; i < ctx->burst_count; ++i) {
      SALTS_LOG_INFO(ctx->logger, "nested", "reentrant log line from consumer callback");
    }
    tlog_flush(ctx->logger);
  }
}

static void test_callback(const log_entry_t *entry, void *user_data) {
  (void)user_data;
  callback_count++;
  printf("  [Callback] level=%s msg=%.*s\n", log_level_name(entry->level),
         (int)entry->message.len, entry->message.data ? entry->message.data : "");
}

static void source_callback(const log_entry_t *entry, void *user_data) {
  (void)user_data;
  callback_file = entry->file;
  callback_line = entry->line;
  callback_count++;
}

static void count_only_callback(const log_entry_t *entry, void *user_data) {
  (void)entry;
  (void)user_data;
  callback_count++;
}

static void capture_message_callback(const log_entry_t *entry, void *user_data) {
  size_t n = entry->message.len < sizeof(callback_message) - 1
                 ? entry->message.len
                 : sizeof(callback_message) - 1;
  callback_user_data = user_data;
  if (n > 0) memcpy(callback_message, entry->message.data, n);
  callback_message[n] = '\0';
  callback_count++;
}

static int component_predicate(const log_entry_t *entry, void *user_data) {
  const char *required = (const char *)user_data;
  size_t required_len;
  if (!required) return 0;
  required_len = strlen(required);
  return entry->component.len == required_len &&
         (required_len == 0 || memcmp(entry->component.data, required, required_len) == 0);
}

static void custom_sink_write_callback(const log_entry_t *entry, void *user_data) {
  size_t n = entry->message.len < sizeof(callback_message) - 1
                 ? entry->message.len
                 : sizeof(callback_message) - 1;
  callback_user_data = user_data;
  if (n > 0) memcpy(callback_message, entry->message.data, n);
  callback_message[n] = '\0';
  custom_write_count++;
}

static void custom_sink_flush_callback(void *user_data) {
  callback_user_data = user_data;
  custom_flush_count++;
}

static void custom_sink_destroy_callback(void *user_data) {
  callback_user_data = user_data;
  custom_destroy_count++;
}

static void blocking_callback(const log_entry_t *entry, void *user_data) {
  (void)entry;
  (void)user_data;
  atomic_store(&blocking_callback_entered, 1);
  while (!atomic_load(&blocking_callback_release)) {
    sync_thread_yield();
  }
}

typedef enum {
  SALTSMQ_ERR_NONE = 0,
  SALTSMQ_ERR_INVALID_ARG = -1,
  SALTSMQ_ERR_NO_MEMORY = -2,
  SALTSMQ_ERR_INVALID_STATE = -3,
  SALTSMQ_ERR_TIMEOUT = -4,
  SALTSMQ_ERR_CONN_FAILED = -5
} saltsmq_error_t;

static const char *saltsmq_strerror_internal(int errnum) {
  switch (errnum) {
  case SALTSMQ_ERR_NONE:
    return "No error";
  case SALTSMQ_ERR_INVALID_ARG:
    return "Invalid argument";
  case SALTSMQ_ERR_NO_MEMORY:
    return "Out of memory";
  case SALTSMQ_ERR_INVALID_STATE:
    return "Invalid socket state";
  case SALTSMQ_ERR_TIMEOUT:
    return "Operation timed out";
  case SALTSMQ_ERR_CONN_FAILED:
    return "Connection failed";
  default:
    return "Unknown error";
  }
}

spec("TLog Tests") {
  it("should create and destroy a logger") {
    tlog_t *logger = tlog_create(NULL);
    check_not_null(logger);
    tlog_destroy(logger);
  }

  it("should handle log levels and console sinks") {
    tlog_config_t config = {.min_level = SALTS_LOG_LEVEL_INFO};

    tlog_t *logger = tlog_create(&config);
    check_not_null(logger);

    console_sink_opts_t sink_opts = {.output = stdout,
                                           .use_colors = 0,
                                           .pattern = NULL};
    tlog_add_sink(logger, sink_console_create(&sink_opts));

    SALTS_LOG_INFO(logger, "test", "Info message");
    SALTS_LOG_WARN(logger, "test", "Warning message");
    SALTS_LOG_ERROR(logger, "test", "Error message");
    SALTS_LOG_DEBUG(logger, "test", "Debug message (should not appear)");

    tlog_destroy(logger);
  }

  it("should handle multiple sinks") {
    tlog_config_t config = {.min_level = SALTS_LOG_LEVEL_DEBUG};

    tlog_t *logger = tlog_create(&config);
    check_not_null(logger);

    // Add console sink
    console_sink_opts_t console_opts = {.output = stdout,
                                              .use_colors = 1,
                                              .pattern = SALTS_LOG_FULL_PATTERN};
    tlog_add_sink(logger, sink_console_create(&console_opts));

    // Add file sink
    file_sink_opts_t file_opts = {.path = "test_log.txt",
                                        .max_size = 0,
                                        .max_files = 0,
                                        .append = 0};
    log_sink_t *file_sink = sink_file_create(&file_opts);
    if (file_sink) {
      tlog_add_sink(logger, file_sink);
    }

    SALTS_LOG_INFO(logger, "test", "Multi-sink test message");

    tlog_destroy(logger);
  }

  it("should control log levels dynamically") {
    tlog_t *logger = tlog_create(NULL);
    check_not_null(logger);

    tlog_add_sink(logger, sink_console_create(NULL));

    check_equal(tlog_set_level_ex(logger, SALTS_LOG_LEVEL_WARN), 0);
    check_equal(tlog_get_level(logger), SALTS_LOG_LEVEL_WARN);
    check_equal(tlog_set_level_ex(logger, SALTS_LOG_LEVEL_ERROR), 0);
    check_equal(tlog_get_level(logger), SALTS_LOG_LEVEL_ERROR);
    check_equal(tlog_set_level_ex(logger, (log_level_t)-1), -1);
    check_equal(tlog_get_level(logger), SALTS_LOG_LEVEL_ERROR);
    check_equal(tlog_set_level_ex(logger, (log_level_t)(SALTS_LOG_LEVEL_FATAL + 1)), -1);
    check_equal(tlog_get_level(logger), SALTS_LOG_LEVEL_ERROR);
    check_equal(tlog_set_level_ex(logger, SALTS_LOG_LEVEL_WARN), 0);

    SALTS_LOG_INFO(logger, "test", "Info (should not appear)");
    SALTS_LOG_WARN(logger, "test", "Warning (should appear)");

    tlog_destroy(logger);
  }

  it("should reject invalid logger configuration") {
    tlog_config_t config = {.min_level = (log_level_t)(SALTS_LOG_LEVEL_FATAL + 1)};
    check_null(tlog_create(&config));
  }

  it("should return correct level names") {
    check_equal(log_level_name(SALTS_LOG_LEVEL_DEBUG), "DEBUG");
    check_equal(log_level_name(SALTS_LOG_LEVEL_INFO), "INFO");
    check_equal(log_level_name(SALTS_LOG_LEVEL_WARN), "WARN");
    check_equal(log_level_name(SALTS_LOG_LEVEL_ERROR), "ERROR");
    check_equal(log_level_name(SALTS_LOG_LEVEL_FATAL), "FATAL");

    check_equal(log_level_from_name("DEBUG"), SALTS_LOG_LEVEL_DEBUG);
    check_equal(log_level_from_name("INFO"), SALTS_LOG_LEVEL_INFO);
    check_equal(log_level_from_name("WARN"), SALTS_LOG_LEVEL_WARN);
    check_equal(log_level_from_name("ERROR"), SALTS_LOG_LEVEL_ERROR);
    check_equal(log_level_from_name("FATAL"), SALTS_LOG_LEVEL_FATAL);
  }

  it("should expose log level metadata without changing legacy parsing") {
    const tlog_enum_desc *meta = log_level_t_meta();

    check_equal((int)meta->count, 5);
    check_equal(SALTS_LOG_LEVEL_DEBUG, 0);
    check_equal(SALTS_LOG_LEVEL_FATAL, 4);
    check_equal(log_level_t_to_string(SALTS_LOG_LEVEL_ERROR), "ERROR");
    check_equal(log_level_name((log_level_t)99), "UNKNOWN");
    check_equal(log_level_from_name("SALTS_LOG_LEVEL_ERROR"), SALTS_LOG_LEVEL_INFO);
    check_equal(log_level_from_name(NULL), SALTS_LOG_LEVEL_INFO);
  }

  it("should expose the stable log entry layout as read-only metadata") {
    const tlog_struct_desc *meta = log_entry_t_meta();
    const char *names[] = {
        "level", "timestamp_ms", "thread_id", "component",
        "file", "line", "message"};
    const char *types[] = {
        "log_level_t", "uint64_t", "uint32_t", "vstr",
        "vstr", "int", "vstr"};
    const size_t offsets[] = {
        offsetof(log_entry_t, level),
        offsetof(log_entry_t, timestamp_ms),
        offsetof(log_entry_t, thread_id),
        offsetof(log_entry_t, component),
        offsetof(log_entry_t, file),
        offsetof(log_entry_t, line),
        offsetof(log_entry_t, message)};
    const size_t sizes[] = {
        sizeof(log_level_t), sizeof(uint64_t), sizeof(uint32_t),
        sizeof(vstr), sizeof(vstr), sizeof(int), sizeof(vstr)};
    const size_t aligns[] = {
        _Alignof(log_level_t), _Alignof(uint64_t),
        _Alignof(uint32_t), _Alignof(vstr),
        _Alignof(vstr), _Alignof(int), _Alignof(vstr)};
    const tlog_field_desc *component_field;
    const tlog_field_desc *message_field;

    check_not_null(meta);
    check_equal(meta->name, "log_entry_t");
    check_equal(meta->size, sizeof(log_entry_t));
    check_equal(meta->align, _Alignof(log_entry_t));
    check_equal(meta->field_count, (size_t)7);
    for (size_t i = 0; i < meta->field_count; ++i) {
      check_equal(meta->fields[i].name, names[i]);
      check_equal(meta->fields[i].type_name, types[i]);
      check_equal(meta->fields[i].offset, offsets[i]);
      check_equal(meta->fields[i].size, sizes[i]);
      check_equal(meta->fields[i].align, aligns[i]);
    }

    component_field = tlog_struct_find_field(meta, "component");
    message_field = tlog_struct_find_field(meta, "message");
    check_not_null(component_field);
    check_not_null(message_field);
    if (component_field != NULL)
      check_equal(component_field->type_name, "vstr");
    if (message_field != NULL)
      check_equal(message_field->size, sizeof(vstr));
    check_null(tlog_struct_find_field(meta, "message_len"));
    check_null(tlog_struct_find_field(meta, "missing"));
  }

  it("should handle logging from different components") {
    tlog_t *logger = tlog_create(NULL);
    check_not_null(logger);

    tlog_add_sink(logger, sink_console_create(NULL));

    SALTS_LOG_INFO(logger, "server", "Server message");
    SALTS_LOG_INFO(logger, "client", "Client message");
    SALTS_LOG_INFO(logger, "protocol", "Protocol message");

    tlog_destroy(logger);
  }

  it("should work with the simplified API") {
    // Test auto-creation of default logger
    tlog_t *default_logger = tlog_get_default();
    check_not_null(default_logger);

    // Test simplified macros with printf-style formatting
    const char *url = "http://example.com/invalid";
    int error_code = 404;

    TLOG_INFO("Starting simplified API test");
    TLOG_DEBUGF("Debug message: value={:d}", 42);
    TLOG_WARNF("Warning: {:s} returned code {:d}", url, error_code);
    TLOG_ERRORF("Invalid URL format: {:s}", url);

    // Test with custom logger set as default
    tlog_config_t config = {.min_level = SALTS_LOG_LEVEL_DEBUG};

    tlog_t *custom_logger = tlog_create(&config);
    console_sink_opts_t sink_opts = {.output = stdout,
                                           .use_colors = 1,
                                           .pattern = SALTS_LOG_FULL_PATTERN};
    tlog_add_sink(custom_logger, sink_console_create(&sink_opts));
    tlog_set_default(custom_logger);

    TLOG_INFO("Custom logger with file:line info");
    TLOG_ERRORF("Error with custom config: {:s}", "test error");

    // Reset to auto-created logger
    tlog_set_default(default_logger);
    (void)default_logger;
    TLOG_INFO("Back to auto-created logger");

    tlog_destroy(custom_logger);
  }

  it("should recreate default logger after default destruction") {
    tlog_t *default_logger = tlog_get_default();
    check_not_null(default_logger);
    tlog_destroy(default_logger);

    tlog_t *recreated = tlog_get_default();
    check_not_null(recreated);
    TLOG_INFO("Default logger recreated after destruction");
    tlog_destroy(recreated);
  }

  it("should report async queue size while a sink is blocked") {
    atomic_store(&blocking_callback_entered, 0);
    atomic_store(&blocking_callback_release, 0);

    tlog_t *logger = tlog_create(NULL);
    check_not_null(logger);

    log_sink_t *cb_sink = make_write_sink(blocking_callback, NULL);
    check_not_null(cb_sink);
    tlog_add_sink(logger, cb_sink);

    SALTS_LOG_INFO(logger, "queue", "blocked queue-size sample");
    while (!atomic_load(&blocking_callback_entered)) {
      sync_thread_yield();
    }

    check(tlog_get_queue_size(logger) > 0);
    atomic_store(&blocking_callback_release, 1);
    tlog_flush(logger);
    check_equal(tlog_get_queue_size(logger), 0);

    tlog_destroy(logger);
  }

  it("should handle callback sinks") {
    callback_count = 0;

    tlog_t *logger = tlog_create(NULL);
    check_not_null(logger);

    log_sink_t *cb_sink = make_write_sink(test_callback, NULL);
    check_not_null(cb_sink);
    tlog_add_sink(logger, cb_sink);

    SALTS_LOG_INFO(logger, "test", "First callback message");
    SALTS_LOG_WARN(logger, "test", "Second callback message");
    SALTS_LOG_ERROR(logger, "test", "Third callback message");

    tlog_flush(logger); // Wait for async queue to drain before checking count
    check_equal(callback_count, 3);

    tlog_destroy(logger);
  }

  it("should decorate a sink with metrics") {
    callback_count = 0;

    tlog_config_t config = {.min_level = SALTS_LOG_LEVEL_DEBUG};
    tlog_t *logger = tlog_create(&config);
    check_not_null(logger);

    log_sink_t *inner = make_write_sink(count_only_callback, NULL);
    check_not_null(inner);
    log_sink_t *metrics = sink_metrics_create(inner, SALTS_SINK_OWNED);
    check_not_null(metrics);
    tlog_add_sink(logger, metrics);

    SALTS_LOG_INFO(logger, "decorator", "decorated message one");
    SALTS_LOG_WARN(logger, "decorator", "decorated message two");
    tlog_flush(logger);

    sink_metrics_t stats = {0};
    check_equal(sink_metrics_snapshot(metrics, &stats), 0);
    check_equal(callback_count, 2);
    check_equal((size_t)stats.entries_seen, 2);
    check_equal((size_t)stats.entries_forwarded, 2);
    check_equal((size_t)stats.entries_filtered, 0);
    check(stats.bytes_forwarded > 0);

    tlog_destroy(logger);
  }

  it("should reject metrics snapshots for non-metrics sinks") {
    log_sink_t *sink = make_write_sink(count_only_callback, NULL);
    check_not_null(sink);

    sink_metrics_t stats = {0};
    check_equal(sink_metrics_snapshot(sink, &stats), -1);
    check_equal(sink_metrics_snapshot(NULL, &stats), -1);
    check_equal(sink_metrics_snapshot(sink, NULL), -1);

    sink_destroy(sink);
  }

  it("should let a metrics decorator filter before forwarding") {
    callback_count = 0;

    tlog_config_t config = {.min_level = SALTS_LOG_LEVEL_DEBUG};
    tlog_t *logger = tlog_create(&config);
    check_not_null(logger);

    log_sink_t *inner = make_write_sink(count_only_callback, NULL);
    check_not_null(inner);
    log_sink_t *metrics = sink_metrics_create(inner, SALTS_SINK_OWNED);
    check_not_null(metrics);
    check_equal(sink_set_min_level(metrics, SALTS_LOG_LEVEL_WARN), 0);
    check_equal(sink_get_min_level(metrics), SALTS_LOG_LEVEL_WARN);
    tlog_add_sink(logger, metrics);

    SALTS_LOG_DEBUG(logger, "decorator", "filtered debug message");
    SALTS_LOG_ERROR(logger, "decorator", "forwarded error message");
    tlog_flush(logger);

    sink_metrics_t stats = {0};
    check_equal(sink_metrics_snapshot(metrics, &stats), 0);
    check_equal(callback_count, 1);
    check_equal((size_t)stats.entries_seen, 2);
    check_equal((size_t)stats.entries_forwarded, 1);
    check_equal((size_t)stats.entries_filtered, 1);

    tlog_destroy(logger);
  }

  it("should expose sink attributes through accessors") {
    int marker = 7;
    log_sink_t *sink = make_write_sink(count_only_callback, NULL);
    check_not_null(sink);

    check_equal(sink_set_min_level(sink, SALTS_LOG_LEVEL_ERROR), 0);
    check_equal(sink_get_min_level(sink), SALTS_LOG_LEVEL_ERROR);
    check_equal(sink_set_min_level(sink, (log_level_t)-1), -1);
    check_equal(sink_set_min_level(sink, (log_level_t)(SALTS_LOG_LEVEL_FATAL + 1)), -1);
    check_equal(sink_set_user_data(sink, &marker), 0);
    check(sink_get_user_data(sink) == &marker);

    sink_destroy(sink);
  }

  it("should keep ownership with caller when sink attach or decorator creation fails") {
    custom_destroy_count = 0;

    sink_custom_opts_t custom_opts = {
        .write = custom_sink_write_callback,
        .flush = NULL,
        .destroy = custom_sink_destroy_callback,
        .user_data = NULL
    };
    log_sink_t *inner = sink_custom_create(&custom_opts);
    check_not_null(inner);

    sink_filter_opts_t filter_opts = SALTS_SINK_FILTER_OPTS_DEFAULT;
    filter_opts.min_level = SALTS_LOG_LEVEL_ERROR;
    filter_opts.max_level = SALTS_LOG_LEVEL_INFO;
    check_null(sink_filter_create(inner, SALTS_SINK_OWNED, &filter_opts));
    check_equal(custom_destroy_count, 0);

    check_equal(tlog_add_sink(NULL, inner), -1);
    check_equal(custom_destroy_count, 0);
    sink_destroy(inner);
    check_equal(custom_destroy_count, 1);
  }

  it("should decorate a sink with a filter") {
    callback_count = 0;

    tlog_config_t config = {.min_level = SALTS_LOG_LEVEL_DEBUG};
    tlog_t *logger = tlog_create(&config);
    check_not_null(logger);

    log_sink_t *inner = make_write_sink(count_only_callback, NULL);
    check_not_null(inner);
    sink_filter_opts_t opts = SALTS_SINK_FILTER_OPTS_DEFAULT;
    opts.min_level = SALTS_LOG_LEVEL_INFO;
    opts.max_level = SALTS_LOG_LEVEL_ERROR;
    opts.predicate = component_predicate;
    opts.predicate_user_data = "allowed";
    log_sink_t *filter = sink_filter_create(inner, SALTS_SINK_OWNED, &opts);
    check_not_null(filter);
    tlog_add_sink(logger, filter);

    SALTS_LOG_DEBUG(logger, "allowed", "filtered by level");
    SALTS_LOG_INFO(logger, "blocked", "filtered by predicate");
    SALTS_LOG_WARN(logger, "allowed", "forwarded warning");
    SALTS_LOG_FATAL(logger, "allowed", "filtered by max level");
    tlog_flush(logger);

    check_equal(callback_count, 1);

    tlog_destroy(logger);
  }

  it("should decorate a sink with formatting") {
    callback_count = 0;
    callback_message[0] = '\0';
    callback_user_data = NULL;

    tlog_t *logger = tlog_create(NULL);
    check_not_null(logger);

    int marker = 11;
    log_sink_t *inner = make_write_sink(capture_message_callback, &marker);
    check_not_null(inner);
    log_sink_t *format =
        sink_format_create(inner, SALTS_SINK_OWNED, "[{level}] {component}: {message}");
    check_not_null(format);
    tlog_add_sink(logger, format);

    SALTS_LOG_INFO(logger, "fmt", "hello");
    tlog_flush(logger);

    check_equal(callback_count, 1);
    check(callback_user_data == &marker);
    check_equal(callback_message, "[INFO] fmt: hello");

    tlog_destroy(logger);
  }

  it("should fail fast on oversized format patterns") {
    console_sink_opts_t console_opts = {
        .output = stdout,
        .use_colors = 0,
        .pattern = "{message}{message}{message}{message}{message}{message}{message}{message}"
                   "{message}{message}{message}{message}{message}{message}{message}{message}"
                   "{message}"
    };
    check_null(sink_console_create(&console_opts));

    log_sink_t *inner = make_write_sink(count_only_callback, NULL);
    check_not_null(inner);
    log_sink_t *format =
        sink_format_create(inner, SALTS_SINK_OWNED, console_opts.pattern);
    check_null(format);
    sink_destroy(inner);
  }

  it("should support opaque custom sinks") {
    custom_write_count = 0;
    custom_flush_count = 0;
    custom_destroy_count = 0;
    callback_message[0] = '\0';
    callback_user_data = NULL;

    tlog_t *logger = tlog_create(NULL);
    check_not_null(logger);

    int marker = 17;
    sink_custom_opts_t opts = {
        .write = custom_sink_write_callback,
        .flush = custom_sink_flush_callback,
        .destroy = custom_sink_destroy_callback,
        .user_data = &marker
    };
    log_sink_t *sink = sink_custom_create(&opts);
    check_not_null(sink);
    tlog_add_sink(logger, sink);

    SALTS_LOG_INFO(logger, "custom", "custom sink message");
    tlog_flush(logger);
    check_equal(custom_write_count, 1);
    check_equal(custom_flush_count, 1);
    check(callback_user_data == &marker);
    check_equal(callback_message, "custom sink message");

    tlog_destroy(logger);
    check_equal(custom_destroy_count, 1);
    check(callback_user_data == &marker);
  }

  it("should capture source only for debug builds by default") {
    callback_count = 0;
    callback_file = vstr_from_buf(NULL, 0);
    callback_line = 0;

    tlog_t *logger = tlog_create(NULL);
    check_not_null(logger);

    log_sink_t *cb_sink = make_write_sink(source_callback, NULL);
    check_not_null(cb_sink);
    tlog_add_sink(logger, cb_sink);

    SALTS_LOG_INFO(logger, "source", "source capture test");
    tlog_flush(logger);

    check_equal(callback_count, 1);
#if SALTS_LOG_CAPTURE_SOURCE
    check(callback_file.len > 0);
    check(callback_file.data != NULL);
    check(callback_line > 0);
    check(strstr(SALTS_LOG_FULL_PATTERN, "{file}") != NULL);
    check(strstr(SALTS_LOG_FULL_PATTERN, "{line}") != NULL);
#else
    check_equal(callback_file.len, (size_t)0);
    check_equal(callback_line, 0);
    check(strstr(SALTS_LOG_FULL_PATTERN, "{file}") == NULL);
    check(strstr(SALTS_LOG_FULL_PATTERN, "{line}") == NULL);
#endif

    tlog_destroy(logger);
  }

  it("should rotate file when written bytes exceed max_size") {
    char base_path[256];
    char rotated_path[300];
    char* sep = "/";
#ifdef _WIN32
    sep = "\\";
#endif
    fs_get_tmpdir(base_path, sizeof(base_path) - 48);
    strcat(base_path, sep);
    strcat(base_path, "test_tlog_rotate.log");
    snprintf(rotated_path, sizeof(rotated_path), "%s.1", base_path);

    fs_unlink(base_path);
    fs_unlink(rotated_path);

    tlog_config_t config = {.min_level = SALTS_LOG_LEVEL_DEBUG};
    tlog_t *logger = tlog_create(&config);
    check_not_null(logger);

    file_sink_opts_t file_opts = {
        .path = base_path,
        .max_size = 128,
        .max_files = 1,
        .append = 0,
        .pattern = "{message}"
    };
    log_sink_t *file_sink = sink_file_create(&file_opts);
    check_not_null(file_sink);
    tlog_add_sink(logger, file_sink);

    for (int i = 0; i < 64; i++) {
      SALTS_LOG_INFOF(logger, "rotate", "rotate-msg-{:04d}-abcdefghijklmnopqrstuvwxyz", i);
    }

    tlog_flush(logger);
    tlog_destroy(logger);

    fs_stat_t st_base = {0};
    fs_stat_t st_rot = {0};
    check_equal(fs_stat(base_path, &st_base), 0);
    check_equal(fs_stat(rotated_path, &st_rot), 0);
    check(st_base.is_file);
    check(st_rot.is_file);
    check_greater((size_t)st_rot.size, 0);

    fs_unlink(base_path);
    fs_unlink(rotated_path);
  }

  it("should append without truncating existing file and preserve multi-file rotation") {
    char base_path[256];
    char rot1_path[300];
    char rot2_path[300];
    char *sep = "/";
#ifdef _WIN32
    sep = "\\";
#endif
    fs_get_tmpdir(base_path, sizeof(base_path) - 48);
    strcat(base_path, sep);
    strcat(base_path, "test_tlog_append_rot.log");
    snprintf(rot1_path, sizeof(rot1_path), "%s.1", base_path);
    snprintf(rot2_path, sizeof(rot2_path), "%s.2", base_path);

    fs_unlink(base_path);
    fs_unlink(rot1_path);
    fs_unlink(rot2_path);

    {
      tlog_config_t config = {.min_level = SALTS_LOG_LEVEL_DEBUG};
      tlog_t *logger = tlog_create(&config);
      check_not_null(logger);
      file_sink_opts_t opts = {
          .path = base_path, .max_size = 0, .max_files = 0, .append = 0, .pattern = "{message}"};
      log_sink_t *sink = sink_file_create(&opts);
      check_not_null(sink);
      tlog_add_sink(logger, sink);
      SALTS_LOG_INFO(logger, "append", "first-session-line");
      tlog_flush(logger);
      tlog_destroy(logger);
    }

    {
      tlog_config_t config = {.min_level = SALTS_LOG_LEVEL_DEBUG};
      tlog_t *logger = tlog_create(&config);
      check_not_null(logger);
      file_sink_opts_t opts = {
          .path = base_path, .max_size = 0, .max_files = 0, .append = 1, .pattern = "{message}"};
      log_sink_t *sink = sink_file_create(&opts);
      check_not_null(sink);
      tlog_add_sink(logger, sink);
      SALTS_LOG_INFO(logger, "append", "second-session-line");
      tlog_flush(logger);
      tlog_destroy(logger);
    }

    {
      fs_buf_t content = {0};
      check_equal(fs_read_file(base_path, &content), 0);
      check_not_null(content.base);
      check(strstr(content.base, "first-session-line") != NULL);
      check(strstr(content.base, "second-session-line") != NULL);
      fs_buf_free(&content);
    }

    {
      tlog_config_t config = {.min_level = SALTS_LOG_LEVEL_DEBUG};
      tlog_t *logger = tlog_create(&config);
      check_not_null(logger);
      file_sink_opts_t opts = {
          .path = base_path, .max_size = 96, .max_files = 2, .append = 1, .pattern = "{message}"};
      log_sink_t *sink = sink_file_create(&opts);
      check_not_null(sink);
      tlog_add_sink(logger, sink);
      for (int i = 0; i < 16; i++) {
        SALTS_LOG_INFOF(logger, "append", "rot2-entry-{:02d}-0123456789abcdef", i);
      }
      tlog_flush(logger);
      tlog_destroy(logger);
    }

    fs_stat_t st_base = {0}, st_rot1 = {0}, st_rot2 = {0};
    check_equal(fs_stat(base_path, &st_base), 0);
    check_equal(fs_stat(rot1_path, &st_rot1), 0);
    check_equal(fs_stat(rot2_path, &st_rot2), 0);
    check_greater((size_t)st_rot1.size, 0);
    check_greater((size_t)st_rot2.size, 0);

    fs_unlink(base_path);
    fs_unlink(rot1_path);
    fs_unlink(rot2_path);
  }

  it("should sustain high-volume async logging without pool exhaustion") {
    callback_count = 0;

    tlog_config_t config = {
        .min_level = SALTS_LOG_LEVEL_DEBUG,
        .buffer_size = 8 * 1024,
        .pool_size = 8 * 1024
    };
    tlog_t *logger = tlog_create(&config);
    check_not_null(logger);

    log_sink_t *cb_sink = make_write_sink(count_only_callback, NULL);
    check_not_null(cb_sink);
    tlog_add_sink(logger, cb_sink);

    const int total_logs = 5000;
    for (int i = 0; i < total_logs; i++) {
      SALTS_LOG_INFOF(logger, "stress", "high-volume message {}", i);
    }

    tlog_flush(logger);
    check_equal(callback_count, total_logs);
    check_equal((int)tlog_get_dropped(logger), 0);

    tlog_destroy(logger);
  }

  it("should perform type-safe logging") {
    // These should work with auto-detection {} or typed placeholders
    TLOG_INFOF("Auto-detected string: {}", "Hello World");
    TLOG_INFOF("Auto-detected int: {}", 42);
    TLOG_INFOF("Auto-detected double: {}", 3.14159);
    TLOG_INFOF("Auto-detected bool: {}", true);

    // Mixed usage
    TLOG_INFOF("Mixed: string={}, int={}, ptr={}", "test", 123,
               (void *)(uintptr_t)0xdeadbeef);

    // Explicit specifiers with auto-detected types
    TLOG_INFOF("Hex int: {:04x}", 255);
    TLOG_INFOF("Padded double: {:08.2f}", 12.3456);
  }

 
  describe("SaltsMQ simulation") {

    it("should log SaltsMQ simulated errors") {
      // Set level to DEBUG so we can see the output
      check_equal(tlog_set_level_ex(tlog_get_default(), SALTS_LOG_LEVEL_DEBUG), 0);

      saltsmq_error_t err = SALTSMQ_ERR_CONN_FAILED;
      TLOG_DEBUGF("Error set: {:s} ({:d})", saltsmq_strerror_internal(err),
                  (int)err);

      // Restoration
      check_equal(tlog_set_level_ex(tlog_get_default(), SALTS_LOG_LEVEL_INFO), 0);
    }
  }

  it("should truncate oversized messages and trailing time_ms tokens without stack overflow") {
    callback_count = 0;
    g_captured_len = 0;

    tlog_t *logger = tlog_create(NULL);
    check_not_null(logger);

    log_sink_t *inner = make_write_sink(capture_len_callback, NULL);
    check_not_null(inner);
    log_sink_t *format =
        sink_format_create(inner, SALTS_SINK_OWNED, "[{level}] {message} {time_ms}");
    check_not_null(format);
    check_equal(tlog_add_sink(logger, format), 0);

    char huge[5200];
    memset(huge, 'A', sizeof(huge) - 1);
    huge[sizeof(huge) - 1] = '\0';
    log_str(logger, SALTS_LOG_LEVEL_INFO, VSTR_LIT("bounds"), VSTR_LIT("test_tlog.c"), 1,
            vstr_from_buf(huge, sizeof(huge) - 1));

    char near_cap[4088];
    memset(near_cap, 'B', sizeof(near_cap) - 1);
    near_cap[sizeof(near_cap) - 1] = '\0';
    log_str(logger, SALTS_LOG_LEVEL_INFO, VSTR_LIT("bounds"), VSTR_LIT("test_tlog.c"), 2,
            vstr_from_buf(near_cap, sizeof(near_cap) - 1));

    tlog_flush(logger);
    check_equal(callback_count, 2);
    check_equal(g_captured_len, (size_t)(SALTS_LOG_MAX_MESSAGE_SIZE - 1));

    tlog_destroy(logger);
  }

  it("should drop instead of deadlocking on re-entrant consumer overflow") {
    tlog_config_t config = {
        .min_level = SALTS_LOG_LEVEL_INFO,
        .buffer_size = 1024, /* Clamped to 1024 slots */
        .pool_size = 64 * 1024
    };
    tlog_t *logger = tlog_create(&config);
    check_not_null(logger);

    reentrant_sink_ctx_t ctx = {.logger = logger, .burst_count = 1200};
    log_sink_t *cb_sink = make_write_sink(reentrant_sink_callback, &ctx);
    check_not_null(cb_sink);
    check_equal(tlog_add_sink(logger, cb_sink), 0);

    SALTS_LOG_INFO(logger, "trigger", "kickoff");
    tlog_flush(logger);
    check(tlog_get_dropped(logger) > 0);

    tlog_destroy(logger);
  }

 }
