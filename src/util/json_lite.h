// json_lite.h — the small, dependency-free JSON reader used by the host.
//
// The host only reads records it wrote itself (flat JSON objects) and a few
// line-delimited responses from ndsrecomp's debug server. That does not
// justify a full JSON library in the desktop binary, so this helper handles:
//   - flat objects: {"a":"str","b":12,"c":true}
//   - value lookup in larger objects: "key":123 / "key":"text"
// Strings understand \" \\ \n \r \t \uXXXX (basic BMP).
#pragma once

#include <cstdint>
#include <map>
#include <string>
#include <string_view>
#include <vector>

namespace moon::jsonlite {

std::string escape(std::string_view value);
std::string unescape(std::string_view value);

// Parse one flat object. Nested objects/arrays are preserved as their raw
// source text under the key (which is enough for passthrough fields).
bool parse_flat_object(std::string_view line,
                       std::map<std::string, std::string>* out);

// Locate `"key"` followed by `:` in `text` (outside strings is not tracked;
// callers use controlled payloads). Returns the offset of the value.
bool find_value(std::string_view text, std::string_view key,
                std::size_t* value_offset);

bool get_string(std::string_view text, std::string_view key, std::string* out);
bool get_u64(std::string_view text, std::string_view key, uint64_t* out);
bool get_i64(std::string_view text, std::string_view key, int64_t* out);
bool get_bool(std::string_view text, std::string_view key, bool* out);

// Split the objects inside a JSON array named `key`: {"entries":[{...},{...}]}
// Returns the raw `{...}` slices.
bool array_objects(std::string_view text, std::string_view key,
                   std::vector<std::string>* out);

}  // namespace moon::jsonlite
