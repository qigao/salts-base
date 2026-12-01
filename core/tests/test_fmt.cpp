#include <core/fmt.h>
#include "tinytest.hpp"

#include <chrono>
#include <cstdint>
#include <cstring>
#include <string>
#include <string_view>

enum class fmt_test_color : unsigned short { blue = 7 };

namespace fmt_adl_test {
struct point {
  int x;
  int y;
};

inline void fmt_format(fmt_buffer_t &buf, const point &p) {
  buf.print("({},{})", p.x, p.y);
}

struct segment {
  point a;
  point b;
};

inline void fmt_format(fmt_buffer_t &buf, const segment &s) {
  buf.print("{}->{}", s.a, s.b);
}
} // namespace fmt_adl_test

spec("FMT C++ Tests") {
  it("should expose the same fmt metadata in C++") {
    const fmt_enum_desc *meta = fmt_type_t_meta();
    fmt_type_t parsed = FMT_TYPE_NONE;

    check_not_null(meta);
    check_equal(meta->count, static_cast<size_t>(15));
    check_equal(fmt_type_t_to_symbol(FMT_TYPE_DOUBLE), "FMT_TYPE_DOUBLE");
    check_true(fmt_type_t_from_string("time", &parsed));
    check_equal(parsed, FMT_TYPE_TIME);
  }

  it("should preserve builtin overload mappings") {
    fmt_arg_t float_arg = FMT_ARG(3.25f);
    char mutable_text[] = "hello";
    const char *const_text = "world";
    int value = 10;
    void *ptr = &value;
    const void *const_ptr = &value;
    vstr view = vstr_from_cstr("view");
    wall_time_t time_value = {42, 7};

    check_equal(FMT_ARG(static_cast<char>('a')).type, FMT_TYPE_CHAR);
    check_equal(FMT_ARG(static_cast<signed char>(-1)).type, FMT_TYPE_CHAR);
    check_equal(FMT_ARG(static_cast<unsigned char>(1)).type, FMT_TYPE_CHAR);
    check_equal(FMT_ARG(static_cast<short>(-2)).type, FMT_TYPE_INT);
    check_equal(FMT_ARG(static_cast<unsigned short>(2)).type, FMT_TYPE_UINT);
    check_equal(FMT_ARG(42).type, FMT_TYPE_INT);
    check_equal(FMT_ARG(42u).type, FMT_TYPE_UINT);
    check_equal(FMT_ARG(42L).type, FMT_TYPE_LONG);
    check_equal(FMT_ARG(42UL).type, FMT_TYPE_ULONG);
    check_equal(FMT_ARG(42LL).type, FMT_TYPE_LLONG);
    check_equal(FMT_ARG(42ULL).type, FMT_TYPE_ULLONG);
    check_equal(float_arg.type, FMT_TYPE_DOUBLE);
    check_equal(float_arg.val.f, 3.25);
    check_equal(FMT_ARG(3.14).type, FMT_TYPE_DOUBLE);
    check_equal(FMT_ARG(true).type, FMT_TYPE_BOOL);
    check_equal(FMT_ARG(mutable_text).type, FMT_TYPE_STR);
    check_equal(FMT_ARG(const_text).type, FMT_TYPE_STR);
    check_equal(FMT_ARG(ptr).type, FMT_TYPE_PTR);
    check_equal(FMT_ARG(const_ptr).type, FMT_TYPE_PTR);
    check_equal(FMT_ARG(view).type, FMT_TYPE_STRV);
    check_equal(FMT_ARG(time_value).type, FMT_TYPE_TIME);
  }

  it("should preserve C++ adapters") {
    std::string text = "owned";
    std::string_view text_view = "borrowed";
    auto time_point = std::chrono::system_clock::time_point(std::chrono::seconds(42));

    check_equal(FMT_ARG(text).type, FMT_TYPE_STR);
    check_equal(FMT_ARG(text_view).type, FMT_TYPE_STRV);
    check_equal(FMT_ARG(fmt_test_color::blue).type, FMT_TYPE_UINT);
    check_equal(FMT_ARG(time_point).type, FMT_TYPE_TIME);
  }

  it("should separate raw text from formatted arguments") {
    char buf[128];

    check_equal(fmt_text(buf, sizeof(buf), "literal"), 7);
    check_equal(buf, "literal");
    check_equal(fmt(buf, sizeof(buf), "{}:{}", 7, "ok"), 4);
    check_equal(buf, "7:ok");
    check_equal(fmt(buf, sizeof(buf), "{}{}{}{}{}{}{}{}", 1, 2, 3, 4, 5, 6, 7, 8), 8);
    check_equal(buf, "12345678");
  }

  it("should isolate multiple and nested ADL custom formatters") {
    char buf[128];
    fmt_adl_test::point p1{1, 2};
    fmt_adl_test::point p2{3, 4};
    fmt_adl_test::segment seg{{5, 6}, {7, 8}};

    fmt(buf, sizeof(buf), "{} {} {}", p1, p2, seg);
    check_equal(buf, "(1,2) (3,4) (5,6)->(7,8)");

    tstr dyn = tstr_format("{}|{}", p1, p2);
    check_not_null(dyn);
    check_equal(dyn, "(1,2)|(3,4)");
    tstr_free(dyn);
  }

  it("should guard fmt_buffer_t::write against size_t overflow and truncate safely") {
    char raw[8] = "xxxxxxx";
    fmt_buffer_t fb(raw, sizeof(raw));

    fb.write("abcdef", 6);
    check_equal(raw, "abcdef");
    check_equal(fb.pos, static_cast<size_t>(6));

    /* Must clamp to remaining 1 byte and must not wrap pos + len on SIZE_MAX. */
    fb.write("Z!", SIZE_MAX);
    check_equal(raw, "abcdefZ");
    check_equal(fb.pos, static_cast<size_t>(7));
  }

  it("should floor pre-1970 chrono time_point fractional seconds") {
    auto pre_epoch =
        std::chrono::system_clock::time_point(std::chrono::milliseconds(-500));
    fmt_arg_t arg = FMT_ARG(pre_epoch);

    check_equal(arg.type, FMT_TYPE_TIME);
    check_equal(arg.val.tv.tv_sec, static_cast<int64_t>(-1));
    check_equal(arg.val.tv.tv_usec, static_cast<int32_t>(500000));
  }
}
