#include "json_lexer_whitespace.h"
#include "jsonpath_contains.h"
#include "jsonpath_utf8.h"
#include "tinytest.h"

#include <string.h>

suite("jsonpath and lexer SIMD helpers") {
  group("contains helpers") {
    it("matches substrings like strstr over edge cases") {
      static const char *pairs[][2] = {
          {"", ""},        {"abc", ""},   {"", "a"},     {"a", "a"},
          {"a", "b"},      {"abc", "abc"}, {"abc", "b"}, {"abc", "bc"},
          {"abc", "abcd"}, {"aaaa", "aa"}, {"banana", "nan"}, {"x", "xyz"},
      };
      size_t i;
      for (i = 0; i < sizeof(pairs) / sizeof(pairs[0]); ++i) {
        const char *h = pairs[i][0];
        const char *n = pairs[i][1];
        size_t hlen = strlen(h);
        size_t nlen = strlen(n);
        int expected = strstr(h, n) != NULL;
        check_equal(jsonpath_contains_scalar(h, hlen, n, nlen), expected);
        check_equal(jsonpath_contains_simde(h, hlen, n, nlen), expected);
      }
    }

    it("agrees with strstr over a generated buffer") {
      static const char alphabet[] = "abcdefghijklmnopqrstuvwxyz0123456789";
      enum { BUF_LEN = 2048 };
      char buf[BUF_LEN + 1];
      size_t i;
      for (i = 0; i < BUF_LEN; ++i) buf[i] = alphabet[i % (sizeof(alphabet) - 1)];
      buf[BUF_LEN] = '\0';
      for (i = 0; i < sizeof(alphabet) - 1; ++i) {
        char needle[3] = {alphabet[i], alphabet[(i * 7 + 3) % (sizeof(alphabet) - 1)], '\0'};
        int expected = strstr(buf, needle) != NULL;
        check_equal(jsonpath_contains_simde(buf, BUF_LEN, needle, 2), expected);
      }
      check_equal(jsonpath_contains_simde(buf, BUF_LEN, "zzzz", 4), 0);
      check_equal(jsonpath_contains_simde(buf, BUF_LEN, "a", 1), 1);
    }

    it("matches case-insensitively identically between SIMDe and scalar including embedded NULs") {
      const char haystack[] = "0123456789abcdef_Alpha\0Beta_GAMMA_99";
      const size_t hlen = sizeof(haystack) - 1U;
      const struct {
        const char *needle;
        size_t nlen;
        int expected;
      } cases[] = {
          {"", 0U, 1},
          {"alpha\0beta", 10U, 1},
          {"ALPHA\0BETA", 10U, 1},
          {"alpha\0zzz", 9U, 0},
          {"_gamma_", 7U, 1},
          {"99", 2U, 1},
          {"missing", 7U, 0},
      };
      for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i) {
        int s = jsonpath_contains_ci_scalar(haystack, hlen, cases[i].needle, cases[i].nlen);
        int v = jsonpath_contains_ci_simde(haystack, hlen, cases[i].needle, cases[i].nlen);
        check_equal(s, cases[i].expected);
        check_equal(v, cases[i].expected);
      }
    }
  }

  group("unescaped JSON string SIMD scan") {
    it("matches scalar scan across ASCII, UTF-8 multibyte, quotes, escapes, and control bytes") {
      unsigned char buf[96];
      for (size_t i = 0; i < sizeof(buf); ++i) {
        buf[i] = (i % 5U == 0U) ? 0xE4U : ((i % 5U == 1U) ? 0xB8U : (unsigned char)('a' + (i % 20U)));
      }
      const unsigned char specials[] = {'"', '\\', 0x00U, 0x0AU, 0x1FU};
      for (size_t s = 0; s < sizeof(specials); ++s) {
        for (size_t pos = 0; pos < sizeof(buf); ++pos) {
          unsigned char saved = buf[pos];
          buf[pos] = specials[s];
          for (size_t start = 0; start <= pos; ++start) {
            const char *p = (const char *)buf + start;
            const char *end = (const char *)buf + sizeof(buf);
            const char *scalar = json_scan_unescaped_string_scalar(p, end);
            const char *simde = json_scan_unescaped_string_simde(p, end);
            check_true(scalar == simde);
            check_true(simde == (const char *)buf + pos);
          }
          buf[pos] = saved;
        }
      }
    }
  }

  group("utf8 length") {
    it("counts UTF-8 code points identically with SIMDe and scalar scans") {
      const unsigned char mixed[] = {
          0x61, 0x62, 0xC3, 0xA9, 0xE4, 0xB8, 0xAD, 0xF0, 0x9F, 0x98, 0x80,
          0x80, 0xBF, 0xC2, 0x80, 0xE1, 0x80, 0x80, 0x00, 0x7F, 0x80,
      };
      const size_t mixed_len = sizeof(mixed);
      for (size_t start = 0; start < mixed_len; ++start) {
        for (size_t len = 0; len <= mixed_len - start; ++len) {
          int scalar = (int)jsonpath_utf8_length_scalar((const char *)mixed + start, len);
          int simde = (int)jsonpath_utf8_length_simde((const char *)mixed + start, len);
          check_equal(scalar, simde);
        }
      }

      unsigned char wide[64];
      for (size_t i = 0; i < sizeof(wide); ++i)
        wide[i] = (i % 4U == 0U) ? 0x61U : 0x80U;
      for (size_t start = 0; start < sizeof(wide); ++start) {
        int scalar = (int)jsonpath_utf8_length_scalar((const char *)wide + start, sizeof(wide) - start);
        int simde = (int)jsonpath_utf8_length_simde((const char *)wide + start, sizeof(wide) - start);
        check_equal(scalar, simde);
      }

      check_equal((int)jsonpath_utf8_length_scalar("", 0), 0);
      check_equal((int)jsonpath_utf8_length_simde("", 0), 0);
      check_equal((int)jsonpath_utf8_length_simde("\xe4\xb8\xad\xe6\x96\x87", 6), 2);
    }
  }
}
