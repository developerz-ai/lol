#pragma once

// JSON written straight into the string it ends up in. A request holds the whole conversation, so
// its body is written once, front to back, with no tree of it in between; the bytes are those
// boost::json::serialize gives for the tree.

#include <boost/json/object.hpp>
#include <boost/json/value.hpp>

#include <concepts>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <utility>

namespace lol::provider::json {

// Commas come by themselves; that what is begun is ended, and that a key stands before each value
// of an object, is the caller's to see to. Text is taken byte by byte: one that is no UTF-8 stays
// none (detail::json_post repairs a body).
class Writer {
public:
    // `bytes`: how long the text is likely to be, for the one allocation.
    explicit Writer(std::size_t bytes = 0) { out_.reserve(bytes); }

    Writer& begin_object() { return open('{'); }

    Writer& end_object() { return close('}'); }

    Writer& begin_array() { return open('['); }

    Writer& end_array() { return close(']'); }

    Writer& key(std::string_view name);

    Writer& string(std::string_view text);
    // The same in pieces: any number of add() between the two.
    Writer& begin_string();
    Writer& add(std::string_view text);
    Writer& end_string();
    // The JSON of `o` as a string: a tool call's arguments in OpenAI's formats.
    Writer& string_of(const boost::json::object& o);

    Writer& number(std::int64_t n);
    Writer& boolean(bool b);
    Writer& null();
    Writer& value(const boost::json::value& v);
    Writer& value(const boost::json::object& o);

    Writer& member(std::string_view name, std::string_view text) { return key(name).string(text); }

    Writer& member(std::string_view name, std::int64_t n) { return key(name).number(n); }

    // Of a bool alone: a pointer, a literal's too, would rather be one than a string_view.
    template <std::same_as<bool> B>
    Writer& member(std::string_view name, B b) {
        return key(name).boolean(b);
    }

    Writer& member(std::string_view name, const boost::json::object& o) {
        return key(name).value(o);
    }

    // Puts `json` as it is at `at`, a size() from before: for what is known only after the rest.
    void insert(std::size_t at, std::string_view json) { out_.insert(at, json); }

    [[nodiscard]] std::size_t size() const { return out_.size(); }

    [[nodiscard]] char at(std::size_t i) const { return out_[i]; }

    [[nodiscard]] std::string take() && { return std::move(out_); }

private:
    Writer& open(char bracket);
    Writer& close(char bracket);
    void separate();

    std::string out_{};
    std::string spare_{}; // string_of()'s, kept for the next one
};

// How long the JSON of `o` is.
[[nodiscard]] std::size_t size_of(const boost::json::object& o);

} // namespace lol::provider::json
