#include "lol/provider/json_writer.hpp"

#include <boost/json/serialize.hpp>

#include <array>
#include <bit>
#include <charconv>
#include <cstring>
#include <limits>

namespace lol::provider::json {

namespace {

static_assert(std::endian::native == std::endian::little); // plain_run counts from the low byte

// Of eight bytes, the high bit of each that JSON escapes: a control character, `"` or `\`. One
// above such a byte may be marked wrongly: only the lowest is to be read.
std::uint64_t escaped_in(std::uint64_t eight) {
    constexpr std::uint64_t kOnes = 0x0101010101010101U;
    const auto below = [](std::uint64_t v, std::uint64_t n) {
        return (v - (kOnes * n)) & ~v & (kOnes << 7U);
    };
    // With its second bit flipped `"` is a space, and a control character still one: under `!`,
    // both, and nothing else is.
    return below(eight ^ (kOnes * 2), '!') | below(eight ^ (kOnes * '\\'), 1);
}

// How many bytes at the start of `s` JSON takes as they are.
std::size_t plain_run(std::string_view s) {
    std::size_t at = 0;
    std::uint64_t eight = 0;
    for (; s.size() - at >= sizeof eight; at += sizeof eight) {
        std::memcpy(&eight, s.data() + at, sizeof eight); // of a fixed size it is one load
        if (const auto escaped = escaped_in(eight); escaped != 0) {
            return at + (static_cast<std::size_t>(std::countr_zero(escaped)) / 8);
        }
    }
    while (at < s.size() && static_cast<unsigned char>(s[at]) >= ' ' && s[at] != '"' &&
           s[at] != '\\') {
        ++at;
    }
    return at;
}

// Takes what a string takes and keeps its size alone.
struct Count {
    std::size_t size = 0;

    void operator+=(char /*c*/) { ++size; }

    void operator+=(std::string_view text) { size += text.size(); }
};

template <typename Out>
void write_escape(Out& out, char c) {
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
        out += std::string_view{"u00"};
        out += kHex[code >> 4U];
        out += kHex[code & 0x0FU];
    }
    }
}

template <typename Out>
void write_text(Out& out, std::string_view text) {
    while (true) {
        const auto plain = plain_run(text);
        out += text.substr(0, plain);
        if (plain == text.size()) {
            return;
        }
        write_escape(out, text[plain]);
        text.remove_prefix(plain + 1);
    }
}

template <typename Out>
void write(Out& out, std::string_view text) {
    out += '"';
    write_text(out, text);
    out += '"';
}

template <typename Out>
void write(Out& out, std::int64_t n) {
    std::array<char, std::numeric_limits<std::int64_t>::digits10 + 2> digits{}; // and the sign
    const auto* const end = std::to_chars(digits.data(), digits.data() + digits.size(), n).ptr;
    out += std::string_view{digits.data(), static_cast<std::size_t>(end - digits.data())};
}

template <typename Out>
void write(Out& out, const boost::json::value& v);

template <typename Out>
void write(Out& out, const boost::json::object& o) {
    char before = '{';
    for (const auto& member : o) {
        out += before;
        write(out, std::string_view{member.key()});
        out += ':';
        write(out, member.value());
        before = ',';
    }
    out += std::string_view{o.empty() ? "{}" : "}"};
}

template <typename Out>
void write(Out& out, const boost::json::value& v) {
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
        out += std::string_view{array->empty() ? "[]" : "]"};
    } else if (const auto* n = v.if_int64()) {
        write(out, *n);
    } else {
        out += std::string_view{boost::json::serialize(v)};
    }
}

} // namespace

// Before anything but an end. Whether something stands before it in its object or array shows in
// the last byte: only an opening bracket and a key's colon are no end of a value.
void Writer::separate() {
    if (!out_.empty() && out_.back() != '{' && out_.back() != '[' && out_.back() != ':') {
        out_ += ',';
    }
}

Writer& Writer::open(char bracket) {
    separate();
    out_ += bracket;
    return *this;
}

Writer& Writer::close(char bracket) {
    out_ += bracket;
    return *this;
}

Writer& Writer::key(std::string_view name) {
    string(name);
    out_ += ':';
    return *this;
}

Writer& Writer::string(std::string_view text) {
    return begin_string().add(text).end_string();
}

Writer& Writer::begin_string() {
    separate();
    out_ += '"';
    return *this;
}

Writer& Writer::add(std::string_view text) {
    write_text(out_, text);
    return *this;
}

Writer& Writer::end_string() {
    out_ += '"';
    return *this;
}

Writer& Writer::string_of(const boost::json::object& o) {
    spare_.clear();
    write(spare_, o);
    return string(spare_);
}

Writer& Writer::number(std::int64_t n) {
    separate();
    write(out_, n);
    return *this;
}

Writer& Writer::boolean(bool b) {
    separate();
    out_ += b ? "true" : "false";
    return *this;
}

Writer& Writer::null() {
    separate();
    out_ += "null";
    return *this;
}

Writer& Writer::value(const boost::json::value& v) {
    separate();
    write(out_, v);
    return *this;
}

Writer& Writer::value(const boost::json::object& o) {
    separate();
    write(out_, o);
    return *this;
}

std::size_t size_of(const boost::json::object& o) {
    Count count;
    write(count, o);
    return count.size;
}

} // namespace lol::provider::json
