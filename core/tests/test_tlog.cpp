#include <core/tlog.h>
#include <core/tlog_helper.h>
#include "tinytest.hpp"
#include <string>
#include <vector>
#include <cstdio>

namespace tlog_adl_test {
struct endpoint {
  const char *host;
  int port;
};

inline void fmt_format(fmt_buffer_t &buf, const endpoint &ep) {
  buf.print("{}:{}", ep.host, ep.port);
}
} // namespace tlog_adl_test

static std::string g_last_cpp_log;
static void capture_cpp_log(const log_entry_t *entry, void *user_data) {
  (void)user_data;
  if (entry && entry->message.data) {
    g_last_cpp_log.assign(entry->message.data, entry->message.len);
  } else {
    g_last_cpp_log.clear();
  }
}

spec("TLog C++ Tests") {

  it("should expose log entry metadata to C++ consumers") {
    const tlog_struct_desc *meta = log_entry_t_meta();

    check_not_null(meta);
    check(meta->field_count == static_cast<size_t>(7));
    check(meta->fields[0].offset == offsetof(log_entry_t, level));
    check(meta->fields[6].offset == offsetof(log_entry_t, message));
    check(tlog_struct_find_field(meta, "message_len") == nullptr);
  }

  it("should log const char* with {}") {
    const char* msg = "hello from const char*";
    TLOG_INFOF("const char*: {}", msg);
  }

  it("should log string literal with {}") {
    TLOG_INFOF("literal: {}", "hello literal");
  }

  it("should log int with {}") {
    int x = 42;
    TLOG_INFOF("int: {}", x);
  }

  it("should log double with {}") {
    double d = 3.14159;
    TLOG_INFOF("double: {}", d);
  }

  it("should log size_t with {}") {
    size_t sz = 1024;
    TLOG_INFOF("size_t: {}", sz);
  }

  it("should log bool with {}") {
    TLOG_INFOF("bool true: {}", true);
    TLOG_INFOF("bool false: {}", false);
  }

  it("should log std::string with {}") {
    std::string s = "hello from std::string";
    TLOG_INFOF("std::string: {}", s);
    // Verify it doesn't print a pointer address
    printf("[VERIFY] std::string value: '%s'\n", s.c_str());
  }

  it("should log std::string .c_str() with {}") {
    std::string s = "hello via c_str";
    TLOG_INFOF("c_str: {}", s.c_str());
  }

  it("should log mixed types") {
    std::string name = "Alice";
    int age = 30;
    double score = 95.5;
    TLOG_INFOF("name={} age={} score={}", name, age, score);
    // Also with .c_str() for comparison
    TLOG_INFOF("name={} age={} score={}", name.c_str(), age, score);
  }

  it("should log pointer with {}") {
    int x = 42;
    TLOG_INFOF("pointer: {}", static_cast<void *>(&x));
  }

  it("should log enum with {}") {
    enum Color { RED = 0, GREEN = 1, BLUE = 2 };
    Color c = GREEN;
    TLOG_INFOF("enum: {}", c);
  }

  it("should keep TLOG_VEC alive across statements and isolate multiple ADL args") {
    tlog_t *logger = tlog_create(nullptr);
    check_not_null(logger);
    sink_custom_opts_t opts{capture_cpp_log, nullptr, nullptr, nullptr};
    log_sink_t *cb = sink_custom_create(&opts);
    check_not_null(cb);
    check_equal(tlog_add_sink(logger, cb), 0);

    std::vector<int> nums = {10, 20, 30};
    auto formatted_vec = TLOG_VEC(nums);
    tlog_adl_test::endpoint src{"127.0.0.1", 8080};
    tlog_adl_test::endpoint dst{"10.0.0.1", 9090};

    SALTS_LOG_INFOF(logger, "cpp", "{} -> {} items={}", src, dst, formatted_vec);
    tlog_flush(logger);
    check_equal(g_last_cpp_log, "127.0.0.1:8080 -> 10.0.0.1:9090 items=[10, 20, 30]");

    tlog_destroy(logger);
  }
}
