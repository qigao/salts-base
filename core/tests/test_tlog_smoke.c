#include <core/tlog.h>
#include <tinytest.h>
#include <string.h>

static size_t logged_count = 0u;

static void count_log_entry(const log_entry_t *entry, void *ctx) {
  (void)ctx;
  if (entry && entry->message.len == 4u &&
      memcmp(entry->message.data, "test", 4u) == 0) {
    ++logged_count;
  }
}

spec("Asynchronous TLog custom sink") {
  it("flushes a real log record to the custom sink exactly once") {
    logged_count = 0u;
    tlog_t *logger = tlog_create(NULL);
    check(logger != NULL);

    sink_custom_opts_t opts = {.write = count_log_entry};
    log_sink_t *sink = sink_custom_create(&opts);
    if (sink == NULL) tlog_destroy(logger);
    check(sink != NULL);

    const int admitted = tlog_add_sink(logger, sink);
    if (admitted != 0) {
      sink_destroy(sink);
      tlog_destroy(logger);
    }
    check(admitted == 0);

    check_equal(tlog_set_level_ex(logger, SALTS_LOG_LEVEL_DEBUG), 0);
    log_str(logger, SALTS_LOG_LEVEL_INFO, vstr_from_cstr("core"),
                 vstr_from_buf(NULL, 0), 0, vstr_from_cstr("test"));
    tlog_flush(logger);
    check(logged_count == 1u && tlog_get_written(logger) == 1u &&
          tlog_get_queue_size(logger) == 0u);
    tlog_destroy(logger);
  }
}
