#pragma once

// A bounded map that forgets the least recently used key: O(1) find, put, touch and erase,
// iteration most recent first. Keys are strings (a path, a file identity); the index holds views
// into the list's own keys, so each key is stored once. Not thread-safe: the owner locks.

#include <cstddef>
#include <functional>
#include <iterator>
#include <list>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>

namespace lol::tools {

template <class V>
class Lru {
public:
    using Item = std::pair<const std::string, V>;

    explicit Lru(std::size_t capacity) : capacity_(capacity == 0 ? 1 : capacity) {}

    // Nodes are referenced by the index: a copy would point into the other list.
    Lru(const Lru&) = delete;
    Lru& operator=(const Lru&) = delete;
    Lru(Lru&&) noexcept = default;
    Lru& operator=(Lru&&) noexcept = default;
    ~Lru() = default;

    // Without changing the order.
    [[nodiscard]] V* find(std::string_view key) {
        const auto it = index_.find(key);
        return it == index_.end() ? nullptr : &it->second->second;
    }

    [[nodiscard]] const V* find(std::string_view key) const {
        const auto it = index_.find(key);
        return it == index_.end() ? nullptr : &it->second->second;
    }

    [[nodiscard]] bool contains(std::string_view key) const { return index_.contains(key); }

    // Moves the key to the front; nullptr when absent.
    V* touch(std::string_view key) {
        const auto it = index_.find(key);
        if (it == index_.end()) {
            return nullptr;
        }
        items_.splice(items_.begin(), items_, it->second);
        return &it->second->second;
    }

    // Inserts or replaces at the front; past the capacity the least recent item goes.
    V& put(std::string key, V value) {
        if (V* old = touch(key)) {
            *old = std::move(value);
            return *old;
        }
        items_.emplace_front(std::move(key), std::move(value));
        index_.emplace(std::string_view(items_.front().first), items_.begin());
        if (items_.size() > capacity_) {
            index_.erase(std::string_view(items_.back().first));
            items_.pop_back();
        }
        return items_.front().second;
    }

    bool erase(std::string_view key) {
        const auto it = index_.find(key);
        if (it == index_.end()) {
            return false;
        }
        const auto node = it->second;
        index_.erase(it);
        items_.erase(node);
        return true;
    }

    [[nodiscard]] std::size_t size() const noexcept { return items_.size(); }

    [[nodiscard]] std::size_t capacity() const noexcept { return capacity_; }

    // Most recent first.
    [[nodiscard]] auto begin() noexcept { return items_.begin(); }

    [[nodiscard]] auto end() noexcept { return items_.end(); }

    [[nodiscard]] auto begin() const noexcept { return items_.begin(); }

    [[nodiscard]] auto end() const noexcept { return items_.end(); }

private:
    struct Hash {
        using is_transparent = void;

        std::size_t operator()(std::string_view s) const noexcept {
            return std::hash<std::string_view>{}(s);
        }
    };

    std::size_t capacity_;
    std::list<Item> items_;
    std::unordered_map<std::string_view, typename std::list<Item>::iterator, Hash, std::equal_to<>>
        index_;
};

} // namespace lol::tools
