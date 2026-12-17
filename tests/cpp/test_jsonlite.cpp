// test_jsonlite.cpp — the host's small JSON reader.
#include <cstdio>
#include <map>
#include <string>
#include <vector>

#include "util/json_lite.h"

namespace {

int failures = 0;

void check(bool condition, const char* what) {
    if (!condition) {
        std::fprintf(stderr, "FAIL: %s\n", what);
        ++failures;
    }
}

}  // namespace

int main() {
    using namespace moon::jsonlite;

    check(escape("a\"b\\c\n") == "a\\\"b\\\\c\\n", "escape quotes/slashes");

    std::map<std::string, std::string> fields;
    const bool parsed = parse_flat_object(
        "{\"id\":\"mf-000001\",\"pc\":\"0x02000800\",\"hits\":12,"
        "\"enabled\":true,\"note\":\"quote \\\" and newline\\n\","
        "\"nested\":{\"a\":1}}",
        &fields);
    check(parsed, "flat object parses");
    check(fields["id"] == "mf-000001", "string field");
    check(fields["pc"] == "0x02000800", "hex string field");
    check(fields["hits"] == "12", "number field");
    check(fields["enabled"] == "true", "boolean field");
    check(fields["note"] == "quote \" and newline\n", "escapes decode");
    check(fields["nested"] == "{\"a\":1}", "nested value kept raw");
    check(!parse_flat_object("not json", &fields), "garbage rejected");
    check(!parse_flat_object("{\"a\":1", &fields), "unterminated rejected");

    const std::string reply =
        "{\"ok\":true,\"w\":256,\"h\":192,\"rgb\":\"00ff00\","
        "\"entries\":[{\"cpu\":9,\"pc\":33556480,\"thumb\":false},"
        "{\"cpu\":7,\"pc\":37224448,\"thumb\":true}],\"note\":\"a,b}[]\"}";

    std::string text;
    check(get_string(reply, "rgb", &text) && text == "00ff00",
          "get_string");
    uint64_t number = 0;
    check(get_u64(reply, "w", &number) && number == 256, "get_u64");
    check(get_u64(reply, "missing", &number) == false, "missing u64");
    bool flag = false;
    check(get_bool(reply, "ok", &flag) && flag, "get_bool");
    int64_t signed_number = 0;
    check(get_i64(reply, "h", &signed_number) && signed_number == 192,
          "get_i64");

    std::vector<std::string> objects;
    check(array_objects(reply, "entries", &objects) && objects.size() == 2,
          "array_objects count");
    if (objects.size() == 2) {
        uint64_t pc = 0;
        check(get_u64(objects[0], "pc", &pc) && pc == 33556480,
              "first entry pc");
        bool thumb = false;
        check(get_bool(objects[0], "thumb", &thumb) && !thumb,
              "first entry thumb false");
        check(get_bool(objects[1], "thumb", &thumb) && thumb,
              "second entry thumb true");
    }

    // Bracket/quote awareness: the trailing note contains '}' and ']' inside
    // a string, which must not terminate the array early.
    check(get_string(reply, "note", &text) && text == "a,b}[]",
          "string with structural characters");

    if (failures == 0) {
        std::printf("jsonlite: all checks passed\n");
        return 0;
    }
    return 1;
}
