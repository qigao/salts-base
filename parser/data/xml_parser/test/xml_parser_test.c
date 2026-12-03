#include <xml_parser/xml_parser.h>

#include "core/cxmem.h"

#include "tinytest.h"

#include <stddef.h>
#include <stdint.h>
#include <string.h>

static xml_location expected_location(const char *input,
                                            const char *position) {
    xml_location location = {0u, 1u, 1u};
    const char *cursor;

    location.byte_offset = (size_t)(position - input);
    for (cursor = input; cursor < position; ++cursor) {
        if (*cursor == '\n') {
            ++location.line;
            location.column = 1u;
        } else {
            ++location.column;
        }
    }
    return location;
}

static void check_location_equal(xml_location actual,
                                 xml_location expected) {
    check_equal(actual.byte_offset, expected.byte_offset);
    check_equal(actual.line, expected.line);
    check_equal(actual.column, expected.column);
}

static void check_view(xml_string_view actual, const char *expected) {
    const size_t expected_size = strlen(expected);
    check_equal(actual.size, expected_size);
    check_not_null(actual.data);
    check_equal(memcmp(actual.data, expected, expected_size), 0);
}

static void check_retained_limit_releases(const char *source,
                                          size_t maximum_bytes) {
    const size_t allocations_before = cxml_test_outstanding_allocations();
    xml_limits limits = xml_default_limits();
    xml_document document = {0};
    xml_diagnostic diagnostic = {0};

    limits.max_retained_string_bytes = maximum_bytes;
    check_equal(xml_parse(&document, source, strlen(source), &limits,
                                &diagnostic),
                SALTS_XML_LIMIT_EXCEEDED);
    check_null(document.impl);
    check_equal(cxml_test_outstanding_allocations(), allocations_before);
}

static void check_malformed_releases_everything(const char *source) {
    const size_t allocations_before = cxml_test_outstanding_allocations();
    xml_document document = {0};
    xml_diagnostic diagnostic = {0};
    const xml_status status =
        xml_parse(
            &document, source, strlen(source), NULL, &diagnostic);

    if (status == SALTS_XML_OK) {
        xml_document_destroy(&document);
        check(false, "malformed source unexpectedly parsed: %s", source);
        check_equal(cxml_test_outstanding_allocations(), allocations_before);
        return;
    }
    check_null(document.impl);
    check_equal(diagnostic.status, status);
    check(cxml_test_outstanding_allocations() == allocations_before,
          "malformed parse leaked cxml storage: %s", source);
}


static uint32_t fuzz_regression_next(uint32_t *state) {
    uint32_t x = *state;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    *state = x != 0u ? x : UINT32_C(0x6d2b79f5);
    return *state;
}

static size_t fuzz_regression_mutate(
    unsigned char *work,
    size_t size,
    size_t max_bytes,
    uint32_t seed,
    size_t iteration) {
    static const unsigned char replacements[] = {
        '<', '>', '&', '"', '\'', '/', '=', ' ', '\n', 0u, 0xffu};
    uint32_t state =
        seed ^ (uint32_t)(iteration * UINT32_C(0x9e3779b9));
    size_t position;
    size_t count;

    if (iteration == 0u) return size;
    if (size == 0u && max_bytes != 0u) {
        work[0] = '<';
        return 1u;
    }

    switch (fuzz_regression_next(&state) % 8u) {
    case 0u:
        position = (size_t)(
            fuzz_regression_next(&state) % (uint32_t)size);
        work[position] ^= (unsigned char)(
            1u << (fuzz_regression_next(&state) & 7u));
        break;
    case 1u:
        position = (size_t)(
            fuzz_regression_next(&state) % (uint32_t)size);
        work[position] =
            replacements[
                fuzz_regression_next(&state) %
                (sizeof(replacements) / sizeof(replacements[0]))];
        break;
    case 2u:
        size = (size_t)(
            fuzz_regression_next(&state) %
            (uint32_t)(size + 1u));
        break;
    case 3u:
        if (size < max_bytes) {
            position = (size_t)(
                fuzz_regression_next(&state) %
                (uint32_t)(size + 1u));
            memmove(
                work + position + 1u,
                work + position,
                size - position);
            work[position] =
                replacements[
                    fuzz_regression_next(&state) %
                    (sizeof(replacements) /
                     sizeof(replacements[0]))];
            ++size;
        }
        break;
    case 4u:
        if (size != 0u) {
            position = (size_t)(
                fuzz_regression_next(&state) %
                (uint32_t)size);
            memmove(
                work + position,
                work + position + 1u,
                size - position - 1u);
            --size;
        }
        break;
    case 5u:
        if (size != 0u && size < max_bytes) {
            position = (size_t)(
                fuzz_regression_next(&state) %
                (uint32_t)size);
            count = 1u + (size_t)(
                fuzz_regression_next(&state) % 16u);
            if (count > size - position)
                count = size - position;
            if (count > max_bytes - size)
                count = max_bytes - size;
            if (count != 0u) {
                memmove(
                    work + position + count,
                    work + position,
                    size - position);
                memcpy(
                    work + position,
                    work + position + count,
                    count);
                size += count;
            }
        }
        break;
    case 6u:
        if (size != 0u) {
            position = (size_t)(
                fuzz_regression_next(&state) %
                (uint32_t)size);
            count = 1u + (size_t)(
                fuzz_regression_next(&state) % 8u);
            if (count > size - position)
                count = size - position;
            memset(
                work + position,
                (fuzz_regression_next(&state) & 1u) != 0u
                    ? 0xff : ' ',
                count);
        }
        break;
    case 7u:
        if (size > 1u) {
            const size_t a = (size_t)(
                fuzz_regression_next(&state) %
                (uint32_t)size);
            const size_t b = (size_t)(
                fuzz_regression_next(&state) %
                (uint32_t)size);
            const unsigned char tmp = work[a];
            work[a] = work[b];
            work[b] = tmp;
        }
        break;
    }
    return size;
}

static void check_fuzz_mutations_release_everything(
    const char *name,
    const char *source,
    size_t seed_index) {
    enum {
        MAX_BYTES = 4096,
        ITERATIONS = 16
    };
    const size_t source_size = strlen(source);
    unsigned char work[MAX_BYTES];
    size_t iteration;

    check(source_size <= (size_t)MAX_BYTES,
          "fuzz regression seed too large: %s", name);
    if (source_size > (size_t)MAX_BYTES) return;

    for (iteration = 0u;
         iteration < (size_t)ITERATIONS;
         ++iteration) {
        const size_t allocations_before =
            cxml_test_outstanding_allocations();
        xml_document document = {0};
        xml_diagnostic diagnostic = {0};
        size_t size;
        xml_status status;

        memcpy(work, source, source_size);
        size = fuzz_regression_mutate(
            work, source_size, MAX_BYTES,
            UINT32_C(0x811c9dc5) ^
                (uint32_t)(
                    seed_index * UINT32_C(0x01000193)),
            iteration);
        status = xml_parse(
            &document, (const char *)work, size,
            NULL, &diagnostic);
        if (status == SALTS_XML_OK)
            xml_document_destroy(&document);
        else
            check_null(document.impl);

        check(
            cxml_test_outstanding_allocations() ==
                allocations_before,
            "fuzz mutation leaked cxml storage: "
            "seed=%s iteration=%zu size=%zu status=%d",
            name, iteration, size, (int)status);
    }
}

static void check_allocation_failures_release_everything(const char *source) {
    enum { MAX_ALLOCATION_FAILURE_POINTS = 512 };
    size_t failure_point;
    bool reached_success = false;

    for (failure_point = 0u;
         failure_point < (size_t)MAX_ALLOCATION_FAILURE_POINTS;
         ++failure_point) {
        const size_t allocations_before = cxml_test_outstanding_allocations();
        xml_document document = {0};
        xml_diagnostic diagnostic = {0};
        xml_status status;

        cxml_test_fail_allocation_after(failure_point);
        status = xml_parse(&document, source, strlen(source), NULL,
                                 &diagnostic);
        cxml_test_clear_allocation_failure();

        if (status == SALTS_XML_OK) {
            xml_document_destroy(&document);
            check_equal(cxml_test_outstanding_allocations(),
                        allocations_before);
            reached_success = true;
            break;
        }

        check_equal(status, SALTS_XML_ALLOCATION_FAILED);
        check_null(document.impl);
        check_equal(diagnostic.status, SALTS_XML_ALLOCATION_FAILED);
        check(cxml_test_outstanding_allocations() == allocations_before,
              "allocation failure point %zu leaked cxml storage: %s",
              failure_point, diagnostic.message);
    }

    check_true(reached_success);
}

suite("bounded XML parser facade") {
    it("releases every deterministic VoiceXML fuzz mutation") {
        static const struct {
            const char *name;
            const char *source;
        } seeds[] = {
            {
                "minimal-valid",
                "<vxml xmlns=\"http://www.w3.org/2001/vxml\" "
                "version=\"2.1\"><form id=\"main\"><block>"
                "<exit/></block></form></vxml>\n"
            },
            {
                "navigation-submit",
                "<vxml xmlns=\"http://www.w3.org/2001/vxml\" "
                "version=\"2.1\"><form><block>"
                "<submit next=\"next.vxml\" method=\"post\"/>"
                "</block></form></vxml>\n"
            },
            {
                "utf8-entities",
                "<vxml xmlns=\"http://www.w3.org/2001/vxml\" "
                "version=\"2.1\"><form id=\"caf\xc3\xa9\">"
                "<block><exit/></block></form></vxml>\n"
            },
            {
                "malformed-entity",
                "<vxml xmlns=\"http://www.w3.org/2001/vxml\" "
                "version=\"2.1\"><form><block id=\"&bogus;\">"
                "<exit/></block></form></vxml>\n"
            },
            {
                "wrong-namespace",
                "<vxml xmlns=\"urn:not-voicexml\" version=\"2.1\">"
                "<form><block><exit/></block></form></vxml>\n"
            }
        };
        size_t index;

        for (index = 0u;
             index < sizeof(seeds) / sizeof(seeds[0]);
             ++index)
            check_fuzz_mutations_release_everything(
                seeds[index].name,
                seeds[index].source,
                index);
    }


    it("maps private cxml allocation failure without terminating the process") {
        static const char source[] = "<root><child/></root>";
        xml_document document = {0};
        xml_diagnostic diagnostic = {0};

        cxml_test_fail_allocation_after(0u);
        check_equal(xml_parse(&document, source, strlen(source), NULL,
                                    &diagnostic),
                    SALTS_XML_ALLOCATION_FAILED);
        cxml_test_clear_allocation_failure();
        check_null(document.impl);
        check_equal(diagnostic.status, SALTS_XML_ALLOCATION_FAILED);
    }

    it("fails fast when a closing tag appears at document root") {
        static const char exact_voice_mutation[] =
            "</xml xmlns=\"http://www.w3.org/2001vvxml\" version=\"2.1\">"
            "<form id=\"main\"><block><exit/></block>";
        static const char simple_root_close[] = "</root>";
        const char *const cases[] = {
            simple_root_close,
            exact_voice_mutation
        };
        size_t index;

        for (index = 0u;
             index < sizeof(cases) / sizeof(cases[0]);
             ++index) {
            xml_document document = {0};
            xml_diagnostic diagnostic = {0};
            check_equal(
                xml_parse(
                    &document,
                    cases[index], strlen(cases[index]),
                    NULL, &diagnostic),
                SALTS_XML_MALFORMED);
            check_null(document.impl);
            check_equal(
                diagnostic.status,
                SALTS_XML_MALFORMED);
            check_contains(
                diagnostic.message,
                "Closing tag");
        }
    }

    it("releases lexer error-token storage for malformed input") {
        check_malformed_releases_everything("<root a='unterminated></root>");
        check_malformed_releases_everything("<root><child a=\"unterminated></root>");
        check_malformed_releases_everything("<root><child @='x'/></root>");
        check_malformed_releases_everything("<root><child a='x' @/></root>");
        check_malformed_releases_everything("<root><child \\ /></root>");
        check_malformed_releases_everything("<root><child a='x'></root>");
    }

    it("releases the partial DOM at every cxml allocation failure point") {
        static const char source[] =
            "<?xml version='1.0' encoding='UTF-8'?>"
            "<root xmlns:p='urn:test' a='1' b='2'>"
            "<?work item?><p:child c='3'>text</p:child>"
            "</root>";

        check_allocation_failures_release_everything("<root/>");
        check_allocation_failures_release_everything(
            "<?xml version='1.0' encoding='UTF-8'?><root/>");
        check_allocation_failures_release_everything(
            "<root xmlns:p='urn:test' a='1' b='2'/>");
        check_allocation_failures_release_everything(
            "<root><?work item?></root>");
        check_allocation_failures_release_everything(
            "<root><!--comment--></root>");
        check_allocation_failures_release_everything(
            "<root xmlns:p='urn:test' p:a='value'/>");
        check_allocation_failures_release_everything(
            "<root a0='0' a1='1' a2='2' a3='3' a4='4' a5='5' a6='6'/>");
        check_allocation_failures_release_everything(
            "<root><p:child xmlns:p='urn:test' c='3'>text</p:child></root>");
        check_allocation_failures_release_everything(source);
    }

    it("retains namespace-aware DOM views and exact source locations") {
        static const char xml[] =
            "<root xmlns='urn:root'>\n"
            "  <p:item xmlns:p='urn:item' p:key='value'>text</p:item>\n"
            "</root>";
        xml_document document = {0};
        xml_diagnostic diagnostic = {0};
        xml_node root;
        xml_node item;
        xml_node text;
        xml_attribute key = {0};
        size_t index;

        check_equal(xml_parse(&document, xml, sizeof(xml) - 1u,
                                    NULL, &diagnostic),
                    SALTS_XML_OK);
        check_not_null(document.impl);

        root = xml_document_root(&document);
        check_not_null(root.impl);
        check_equal(xml_node_type(root), SALTS_XML_ELEMENT);
        check_view(xml_node_qualified_name(root), "root");
        check_view(xml_node_local_name(root), "root");
        check_view(xml_node_namespace_uri(root), "urn:root");
        check_location_equal(xml_node_location(root),
                             expected_location(xml, strstr(xml, "<root")));

        check_equal(xml_node_child_count(root), (size_t)1u);
        item = xml_node_child_at(root, 0u);
        check_equal(xml_node_type(item), SALTS_XML_ELEMENT);
        check_view(xml_node_qualified_name(item), "p:item");
        check_view(xml_node_local_name(item), "item");
        check_view(xml_node_namespace_uri(item), "urn:item");
        check_location_equal(xml_node_location(item),
                             expected_location(xml, strstr(xml, "<p:item")));

        for (index = 0u; index < xml_node_attribute_count(item); ++index) {
            xml_attribute candidate =
                xml_node_attribute_at(item, index);
            xml_string_view name =
                xml_attribute_qualified_name(candidate);
            if (name.size == 5u && memcmp(name.data, "p:key", 5u) == 0) {
                key = candidate;
                break;
            }
        }
        check_not_null(key.impl);
        check_view(xml_attribute_local_name(key), "key");
        check_view(xml_attribute_namespace_uri(key), "urn:item");
        check_view(xml_attribute_value(key), "value");
        check_location_equal(xml_attribute_location(key),
                             expected_location(xml, strstr(xml, "p:key")));

        check_equal(xml_node_child_count(item), (size_t)1u);
        text = xml_node_child_at(item, 0u);
        check_equal(xml_node_type(text), SALTS_XML_TEXT);
        check_view(xml_node_value(text), "text");

        xml_document_destroy(&document);
        check_null(document.impl);
        xml_document_destroy(&document);
    }

    it("serializes bounded mixed child fragments without exposing cxml") {
        static const char xml[] =
            "<root> lead <p:item xmlns:p='urn:item' p:key='a&amp;b'>"
            "x&lt;y</p:item> tail <!--note--><?work value?></root>";
        static const char expected[] =
            " lead <p:item xmlns:p=\"urn:item\" p:key=\"a&amp;b\">"
            "x&lt;y</p:item> tail <!--note--><?work value?>";
        xml_document document = {0};
        xml_diagnostic diagnostic = {0};
        xml_node root;
        char output[256] = {0};
        size_t size = 0u;

        check_equal(xml_parse(&document, xml, sizeof(xml) - 1u,
                                    NULL, &diagnostic),
                    SALTS_XML_OK);
        root = xml_document_root(&document);
        check_equal(xml_serialize_children(
                        root, NULL, 0u, sizeof(output) - 1u, &size),
                    SALTS_XML_OK);
        check_equal(size, sizeof(expected) - 1u);
        check_equal(xml_serialize_children(
                        root, output, size + 1u,
                        sizeof(output) - 1u, &size),
                    SALTS_XML_OK);
        check_equal(output, expected, sizeof(expected));
        check_equal(xml_serialize_children(
                        root, output, size, sizeof(output) - 1u, &size),
                    SALTS_XML_LIMIT_EXCEEDED);
        check_equal(xml_serialize_children(
                        root, NULL, 0u, size - 1u, &size),
                    SALTS_XML_LIMIT_EXCEEDED);
        xml_document_destroy(&document);
    }

    it("serializes empty and whitespace-only child fragments exactly") {
        static const char empty_xml[] = "<root/>";
        static const char whitespace_xml[] = "<root> \n\t </root>";
        xml_document document = {0};
        xml_diagnostic diagnostic = {0};
        char output[16] = {0};
        size_t size = SIZE_MAX;

        check_equal(xml_parse(&document, empty_xml,
                                    sizeof(empty_xml) - 1u,
                                    NULL, &diagnostic), SALTS_XML_OK);
        check_equal(xml_serialize_children(
                        xml_document_root(&document), output,
                        sizeof(output), sizeof(output) - 1u, &size),
                    SALTS_XML_OK);
        check_equal(size, (size_t)0u);
        check_equal(output, "", sizeof(""));
        xml_document_destroy(&document);

        check_equal(xml_parse(&document, whitespace_xml,
                                    sizeof(whitespace_xml) - 1u,
                                    NULL, &diagnostic), SALTS_XML_OK);
        check_equal(xml_serialize_children(
                        xml_document_root(&document), output,
                        sizeof(output), sizeof(output) - 1u, &size),
                    SALTS_XML_OK);
        check_equal(output, " \n\t ", sizeof(" \n\t "));
        xml_document_destroy(&document);
    }

    it("reports the first malformed token location without publishing") {
        static const char xml[] = "<root>\n  <child>\n</root>";
        xml_document document = {0};
        xml_diagnostic diagnostic = {0};

        check_equal(xml_parse(&document, xml, sizeof(xml) - 1u,
                                    NULL, &diagnostic),
                    SALTS_XML_MALFORMED);
        check_null(document.impl);
        check_equal(diagnostic.status, SALTS_XML_MALFORMED);
        check_location_equal(diagnostic.location,
                             expected_location(xml, strrchr(xml, '<') + 2));
        check_contains(diagnostic.message, "Closing tag");
    }

    it("distinguishes entity-bearing text from literal CDATA bytes") {
        static const char xml[] =
            "<r><x>a&amp;b</x><![CDATA[c&amp;d]]></r>";
        xml_document document = {0};
        xml_diagnostic diagnostic = {0};
        xml_node root;
        xml_node element;
        xml_node cdata;

        check_equal(xml_parse(&document, xml, sizeof(xml) - 1u,
                                    NULL, &diagnostic), SALTS_XML_OK);
        root = xml_document_root(&document);
        check_equal(xml_node_child_count(root), (size_t)2u);
        element = xml_node_child_at(root, 0u);
        cdata = xml_node_child_at(root, 1u);
        check_equal(xml_node_type(element), SALTS_XML_ELEMENT);
        check_equal(xml_node_type(cdata), SALTS_XML_TEXT);
        check_view(xml_node_text_view(element), "a&amp;b");
        check_true(xml_node_text_has_entity_reference(element));
        check_view(xml_node_text_view(cdata), "c&amp;d");
        check_false(xml_node_text_has_entity_reference(cdata));
        xml_document_destroy(&document);
    }

    it("retains multiline comment CDATA and PI token locations") {
        static const char xml[] =
            "<r>\r\n"
            "<!-- first\nsecond -->\n"
            "<![CDATA[value\nline]]>\n"
            "<?work value?>\n"
            "</r>";
        xml_document document = {0};
        xml_diagnostic diagnostic = {0};
        xml_node root;
        xml_node comment;
        xml_node cdata;
        xml_node instruction;

        check_equal(xml_parse(&document, xml, sizeof(xml) - 1u, NULL,
                                    &diagnostic),
                    SALTS_XML_OK);
        root = xml_document_root(&document);
        check_equal(xml_node_child_count(root), (size_t)3u);
        comment = xml_node_child_at(root, 0u);
        cdata = xml_node_child_at(root, 1u);
        instruction = xml_node_child_at(root, 2u);
        check_equal(xml_node_type(comment), SALTS_XML_COMMENT);
        check_equal(xml_node_type(cdata), SALTS_XML_TEXT);
        check_equal(xml_node_type(instruction),
                    SALTS_XML_PROCESSING_INSTRUCTION);
        check_location_equal(xml_node_location(comment),
                             expected_location(xml, strstr(xml, "<!--")));
        check_location_equal(xml_node_location(cdata),
                             expected_location(xml, strstr(xml, "<![CDATA[")));
        check_location_equal(xml_node_location(instruction),
                             expected_location(xml, strstr(xml, "work")));
        xml_document_destroy(&document);
    }

    it("rejects embedded NUL before invoking the XML engine") {
        static const char xml[] = {'<', 'r', '/', '>', '\0', '<', 'x', '/', '>'};
        xml_document document = {0};
        xml_diagnostic diagnostic = {0};

        check_equal(xml_parse(&document, xml, sizeof(xml), NULL,
                                    &diagnostic),
                    SALTS_XML_EMBEDDED_NUL);
        check_null(document.impl);
        check_equal(diagnostic.location.byte_offset, (size_t)4u);
        check_equal(diagnostic.location.line, (uint32_t)1u);
        check_equal(diagnostic.location.column, (uint32_t)5u);
    }

    it("accepts exact limits and rejects each limit plus one") {
        static const char xml[] = "<r a='1'><x>v</x></r>";
        xml_limits limits = xml_default_limits();
        xml_document document = {0};
        xml_diagnostic diagnostic = {0};

        limits.max_input_bytes = sizeof(xml) - 1u;
        limits.max_nodes = 3u;
        limits.max_attributes = 1u;
        limits.max_depth = 2u;
        limits.max_retained_string_bytes = 5u;
        check_equal(xml_parse(&document, xml, sizeof(xml) - 1u,
                                    &limits, &diagnostic),
                    SALTS_XML_OK);
        xml_document_destroy(&document);

        limits.max_input_bytes = sizeof(xml) - 2u;
        check_equal(xml_parse(&document, xml, sizeof(xml) - 1u,
                                    &limits, &diagnostic),
                    SALTS_XML_LIMIT_EXCEEDED);
        check_null(document.impl);

        limits = xml_default_limits();
        limits.max_nodes = 2u;
        check_equal(xml_parse(&document, xml, sizeof(xml) - 1u,
                                    &limits, &diagnostic),
                    SALTS_XML_LIMIT_EXCEEDED);

        limits = xml_default_limits();
        limits.max_attributes = 0u;
        check_equal(xml_parse(&document, xml, sizeof(xml) - 1u,
                                    &limits, &diagnostic),
                    SALTS_XML_INVALID_ARGUMENT);

        limits = xml_default_limits();
        limits.max_attributes = 1u;
        check_equal(xml_parse(&document, "<r a='1' b='2'/>",
                                    strlen("<r a='1' b='2'/>"), &limits,
                                    &diagnostic),
                    SALTS_XML_LIMIT_EXCEEDED);

        limits = xml_default_limits();
        limits.max_depth = 1u;
        check_equal(xml_parse(&document, xml, sizeof(xml) - 1u,
                                    &limits, &diagnostic),
                    SALTS_XML_LIMIT_EXCEEDED);

        limits = xml_default_limits();
        limits.max_retained_string_bytes = 4u;
        check_equal(xml_parse(&document, xml, sizeof(xml) - 1u,
                                    &limits, &diagnostic),
                    SALTS_XML_LIMIT_EXCEEDED);
    }

    it("accounts for XML declarations and rejects invalid declaration order") {
        static const char declaration[] =
            "<?xml version='1.0' encoding='UTF-8' standalone='yes'?><r a='1'/>";
        static const char wrong_order[] =
            "<?xml encoding='UTF-8' version='1.0'?><r/>";
        static const char unknown_field[] =
            "<?xml version='1.0' vendor='x'?><r/>";
        static const char invalid_version[] =
            "<?xml version='2.0'?><r/>";
        static const char invalid_encoding[] =
            "<?xml version='1.0' encoding='9-bit'?><r/>";
        static const char invalid_standalone[] =
            "<?xml version='1.0' standalone='true'?><r/>";
        static const char after_pi[] =
            "<?work item?><?xml version='1.0'?><r/>";
        static const char after_whitespace[] =
            " <?xml version='1.0'?><r/>";
        static const char duplicate[] =
            "<?xml version='1.0'?><?xml version='1.0'?><r/>";
        static const char after_root[] =
            "<r/><?xml version='1.0'?>";
        static const char uppercase_target[] =
            "<?XML version='1.0'?><r/>";
        static const char bom_declaration[] =
            "\xEF\xBB\xBF<?xml version='1.0'?><r/>";
        static const char bom_then_whitespace[] =
            "\xEF\xBB\xBF <?xml version='1.0'?><r/>";
        xml_limits limits = xml_default_limits();
        xml_document document = {0};
        xml_diagnostic diagnostic = {0};

        check_equal(xml_parse(&document, declaration,
                                    sizeof(declaration) - 1u, NULL,
                                    &diagnostic),
                    SALTS_XML_OK);
        xml_document_destroy(&document);

        limits.max_nodes = 1u;
        check_equal(xml_parse(&document, declaration,
                                    sizeof(declaration) - 1u, &limits,
                                    &diagnostic),
                    SALTS_XML_LIMIT_EXCEEDED);
        check_null(document.impl);

        limits = xml_default_limits();
        limits.max_attributes = 3u;
        check_equal(xml_parse(&document, declaration,
                                    sizeof(declaration) - 1u, &limits,
                                    &diagnostic),
                    SALTS_XML_LIMIT_EXCEEDED);

        limits = xml_default_limits();
        limits.max_retained_string_bytes = 1u;
        check_equal(xml_parse(&document, declaration,
                                    sizeof(declaration) - 1u, &limits,
                                    &diagnostic),
                    SALTS_XML_LIMIT_EXCEEDED);

        check_equal(xml_parse(&document, wrong_order,
                                    sizeof(wrong_order) - 1u, NULL,
                                    &diagnostic),
                    SALTS_XML_MALFORMED);
        check_equal(xml_parse(&document, unknown_field,
                                    sizeof(unknown_field) - 1u, NULL,
                                    &diagnostic),
                    SALTS_XML_MALFORMED);
        check_equal(xml_parse(&document, invalid_version,
                                    sizeof(invalid_version) - 1u, NULL,
                                    &diagnostic),
                    SALTS_XML_MALFORMED);
        check_equal(xml_parse(&document, invalid_encoding,
                                    sizeof(invalid_encoding) - 1u, NULL,
                                    &diagnostic),
                    SALTS_XML_MALFORMED);
        check_equal(xml_parse(&document, invalid_standalone,
                                    sizeof(invalid_standalone) - 1u, NULL,
                                    &diagnostic),
                    SALTS_XML_MALFORMED);
        check_equal(xml_parse(&document, after_pi,
                                    sizeof(after_pi) - 1u, NULL,
                                    &diagnostic),
                    SALTS_XML_MALFORMED);
        check_equal(xml_parse(&document, after_whitespace,
                                    sizeof(after_whitespace) - 1u, NULL,
                                    &diagnostic),
                    SALTS_XML_MALFORMED);
        check_equal(xml_parse(&document, duplicate,
                                    sizeof(duplicate) - 1u, NULL,
                                    &diagnostic),
                    SALTS_XML_MALFORMED);
        check_equal(xml_parse(&document, after_root,
                                    sizeof(after_root) - 1u, NULL,
                                    &diagnostic),
                    SALTS_XML_MALFORMED);
        check_equal(xml_parse(&document, uppercase_target,
                                    sizeof(uppercase_target) - 1u, NULL,
                                    &diagnostic),
                    SALTS_XML_MALFORMED);
        check_equal(xml_parse(&document, bom_declaration,
                                    sizeof(bom_declaration) - 1u, NULL,
                                    &diagnostic),
                    SALTS_XML_OK);
        xml_document_destroy(&document);
        check_equal(xml_parse(&document, bom_then_whitespace,
                                    sizeof(bom_then_whitespace) - 1u, NULL,
                                    &diagnostic),
                    SALTS_XML_MALFORMED);
    }

    it("releases every unowned node when retained-string admission fails") {
        check_retained_limit_releases("<long/>", 1u);
        check_retained_limit_releases("<r a='value'/>", 2u);
        check_retained_limit_releases("<r xmlns:p='uri'/>", 2u);
        check_retained_limit_releases("<r><?pi value?></r>", 3u);
        check_retained_limit_releases("<?xml version='1.0'?><r/>", 7u);
    }

    it("enforces structural budgets before building the remaining DOM") {
        char xml[512];
        static const char child[] = "<x/>";
        xml_limits limits = xml_default_limits();
        xml_document document = {0};
        xml_diagnostic diagnostic = {0};
        size_t size = 0u;
        size_t index;

        memcpy(xml + size, "<r>", 3u);
        size += 3u;
        for (index = 0u; index < 64u; ++index) {
            memcpy(xml + size, child, sizeof(child) - 1u);
            size += sizeof(child) - 1u;
        }
        memcpy(xml + size, "</r>", 4u);
        size += 4u;

        limits.max_nodes = 1u;
        cxml_test_fail_allocation_after(64u);
        check_equal(xml_parse(&document, xml, size, &limits,
                                    &diagnostic),
                    SALTS_XML_LIMIT_EXCEEDED);
        cxml_test_clear_allocation_failure();
        check_null(document.impl);
        check_contains(diagnostic.message, "max_nodes");
    }

    it("builds and serializes a document through opaque handles") {
        xml_document document = {0};
        xml_node root;
        xml_node name = {0};
        char *serialized;
        size_t serialized_size = 0u;

        check_equal(xml_document_create(&document, "Item"), SALTS_XML_OK);
        root = xml_document_root(&document);
        check_equal(xml_node_add_element(root, "name", &name), SALTS_XML_OK);
        check_equal(xml_node_set_text(name, "salts & utils"), SALTS_XML_OK);
        serialized = xml_document_serialize(&document, &serialized_size);
        check_not_null(serialized);
        if (serialized) {
            check_contains(serialized, "<Item>");
            check_contains(serialized, "salts &amp; utils");
            check_equal(serialized_size, strlen(serialized));
        }
        xml_owned_string_free(serialized);
        xml_document_destroy(&document);
    }

    it("rejects malformed XPath without undefined cleanup") {
        static const char xml[] = "<root><tag>x</tag></root>";
        xml_document document = {0};
        xml_diagnostic parse_diagnostic = {0};
        xml_node_list nodes = {0};
        qvm_diagnostic_t query_diagnostic = {0};

        check_equal(xml_parse(&document, xml, sizeof(xml) - 1u, NULL,
                                    &parse_diagnostic),
                    SALTS_XML_OK);
        check_not_equal(
            xml_document_xpath_query(&document, "//*[", &nodes, NULL,
                                           &query_diagnostic),
            QVM_STATUS_OK);
        check_equal(xml_node_list_size(&nodes), (size_t)0u);
        xml_node_list_destroy(&nodes);
        xml_document_destroy(&document);
    }

    it("returns owned lists of borrowed query and XPath nodes") {
        static const char xml[] = "<fruit><name>banana</name><name>pear</name></fruit>";
        xml_document document = {0};
        xml_diagnostic diagnostic = {0};
        xml_node_list nodes = {0};
        xml_node found;

        check_equal(xml_parse(&document, xml, sizeof(xml) - 1u, NULL, &diagnostic),
                    SALTS_XML_OK);
        found = xml_node_find(xml_document_root(&document), "<name>/");
        check_not_null(found.impl);
        check_equal(xml_node_find_all(xml_document_root(&document), "<name>/", &nodes),
                    SALTS_XML_OK);
        check_equal(xml_node_list_size(&nodes), (size_t)2u);
        xml_node_list_destroy(&nodes);

        check_equal(xml_document_xpath_query(&document, "/fruit/name", &nodes, NULL, NULL),
                    SALTS_XML_OK);
        check_equal(xml_node_list_size(&nodes), (size_t)2u);
        check_equal(xml_node_type(xml_node_list_at(&nodes, 0u)),
                    SALTS_XML_ELEMENT);
        xml_node_list_destroy(&nodes);
        xml_document_destroy(&document);
    }

    it("evaluates numeric XPath predicates, expanded-attribute uniqueness, and post-parse mutation") {
        static const char xml[] =
            "<catalog xmlns:a='urn:dup' xmlns:b='urn:dup'>"
            "  <item id='first' price='9.5'>10</item>"
            "  <item id='second' price='25.0'>42</item>"
            "</catalog>";
        static const char dup_expanded_xml[] =
            "<r xmlns:a='urn:same' xmlns:b='urn:same' a:key='1' b:key='2'/>";
        const size_t allocations_before = cxml_test_outstanding_allocations();
        xml_document document = {0};
        xml_diagnostic diagnostic = {0};
        xml_node_list nodes = {0};
        xml_node root;
        xml_node added = {0};

        check_equal(xml_parse(&document, dup_expanded_xml,
                              sizeof(dup_expanded_xml) - 1u, NULL, &diagnostic),
                    SALTS_XML_MALFORMED);
        check_null(document.impl);
        check_equal(cxml_test_outstanding_allocations(), allocations_before);

        check_equal(xml_parse(&document, xml, sizeof(xml) - 1u, NULL, &diagnostic),
                    SALTS_XML_OK);
        check_equal(xml_document_xpath_query(
                        &document, "/catalog/item[@price > 20]", &nodes, NULL, NULL),
                    QVM_STATUS_OK);
        check_equal(xml_node_list_size(&nodes), (size_t)1u);
        check_view(xml_node_text_view(xml_node_list_at(&nodes, 0u)), "42");
        xml_node_list_destroy(&nodes);

        root = xml_document_root(&document);
        check_equal(xml_node_child_count(root), (size_t)2u);
        check_view(xml_attribute_qualified_name(
                       xml_node_attribute_at(xml_node_child_at(root, 0u), 0u)),
                   "id");
        check_view(xml_attribute_qualified_name(
                       xml_node_attribute_at(xml_node_child_at(root, 0u), 1u)),
                   "price");
        check_equal(xml_node_add_element(root, "item", &added), SALTS_XML_OK);
        check_equal(xml_node_set_text(added, "99"), SALTS_XML_OK);
        check_equal(xml_node_child_count(root), (size_t)3u);
        check_view(xml_node_text_view(xml_node_child_at(root, 2u)), "99");
        xml_document_destroy(&document);
        check_equal(cxml_test_outstanding_allocations(), allocations_before);
    }
}
