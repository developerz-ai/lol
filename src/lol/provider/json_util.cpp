#include "lol/provider/json_util.hpp"

#include <boost/json/serialize.hpp>

#include <algorithm>
#include <bit>
#include <charconv>
#include <cstddef>
#include <cstring>
#include <system_error>

namespace lol::provider::json {

namespace {

static_assert(std::endian::native == std::endian::little); // plain_run counts from the low byte

// How many bytes at the start of `s` JSON takes as they are: up to a control character, `"` or
// `\`. Eight at a time.
std::size_t plain_run(std::string_view s) {
    constexpr std::uint64_t kOnes = 0x0101010101010101U;
    constexpr std::uint64_t kHighs = kOnes << 7U;
    // The high bit of each byte of `v` below `n`. One above such a byte may be marked wrongly, and
    // only the lowest is read.
    const auto below = [](std::uint64_t v, std::uint64_t n) {
        return (v - (kOnes * n)) & ~v & kHighs;
    };
    for (std::size_t at = 0; at < s.size(); at += sizeof(std::uint64_t)) {
        std::uint64_t eight = kOnes * ' '; // past the end: plain
        std::memcpy(&eight, s.data() + at, std::min(sizeof eight, s.size() - at));
        if (const auto escaped = below(eight, ' ') | below(eight ^ (kOnes * '"'), 1) |
                                 below(eight ^ (kOnes * '\\'), 1);
            escaped != 0) {
            return at + (static_cast<std::size_t>(std::countr_zero(escaped)) / 8);
        }
    }
    return s.size();
}

void write_escape(std::string& out, char c) {
    constexpr std::string_view kHex = "0123456789abcdef";
    out += '\\';
    switch (c) {
    case '\b':
        out += 'b';
        break;
    case '\t':
        out += 't';
        break;
    case '\n':
        out += 'n';
        break;
    case '\f':
        out += 'f';
        break;
    case '\r':
        out += 'r';
        break;
    case '"':
    case '\\':
        out += c;
        break;
    default: { // the other control characters
        const auto code = static_cast<unsigned char>(c);
        out += "u00";
        out += kHex[code >> 4U];
        out += kHex[code & 0x0FU];
    }
    }
}

void write(std::string& out, std::string_view text) {
    out += '"';
    while (true) {
        const auto plain = plain_run(text);
        out.append(text.substr(0, plain));
        if (plain == text.size()) {
            break;
        }
        write_escape(out, text[plain]);
        text.remove_prefix(plain + 1);
    }
    out += '"';
}

void write(std::string& out, const boost::json::value& v);

void write(std::string& out, const boost::json::object& o) {
    char before = '{';
    for (const auto& member : o) {
        out += before;
        write(out, std::string_view{member.key()});
        out += ':';
        write(out, member.value());
        before = ',';
    }
    out += o.empty() ? "{}" : "}";
}

void write(std::string& out, const boost::json::value& v) {
    if (const auto* text = v.if_string()) {
        write(out, std::string_view{*text});
    } else if (const auto* object = v.if_object()) {
        write(out, *object);
    } else if (const auto* array = v.if_array()) {
        char before = '[';
        for (const auto& item : *array) {
            out += before;
            write(out, item);
            before = ',';
        }
        out += array->empty() ? "[]" : "]";
    } else {
        out += boost::json::serialize(v);
    }
}

} // namespace

std::string serialized(const boost::json::object& o) {
    std::string out;
    write(out, o);
    return out;
}

std::string serialized(const boost::json::value& v) {
    std::string out;
    write(out, v);
    return out;
}

std::optional<double> number_at(const boost::json::object& o, std::string_view key) {
    const auto* v = o.if_contains(key);
    if (v == nullptr) {
        return std::nullopt;
    }
    if (const auto* d = v->if_double()) {
        return *d;
    }
    if (const auto* i = v->if_int64()) {
        return static_cast<double>(*i);
    }
    if (const auto* u = v->if_uint64()) {
        return static_cast<double>(*u);
    }
    if (const auto* s = v->if_string()) {
        double out = 0;
        const auto* end = s->data() + s->size();
        const auto [ptr, ec] = std::from_chars(s->data(), end, out);
        if (ec == std::errc{} && ptr == end) {
            return out;
        }
    }
    return std::nullopt;
}

} // namespace lol::provider::json
