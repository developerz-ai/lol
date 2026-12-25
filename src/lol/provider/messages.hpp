#pragma once

// A conversation whose messages are shared, never copied: a copy of the list copies one pointer a
// message. An agent's history, the request made from it, and what the hub, the router and a
// failover pass on hold the same messages, so a reply that streams for minutes costs one
// transcript in memory, not four.

#include "lol/provider/message.hpp"

#include <algorithm>
#include <compare>
#include <cstddef>
#include <initializer_list>
#include <iterator>
#include <memory>
#include <utility>
#include <vector>

namespace lol::provider {

// Reads like a `const std::vector<Message>`. A message is immutable once it is in: a change goes
// through edit(), which puts a copy of that one message in its place, so another list that holds
// the old one never sees it.
class Messages {
    using Items = std::vector<std::shared_ptr<const Message>>;

public:
    class Iterator {
    public:
        using iterator_category = std::random_access_iterator_tag;
        using value_type = Message;
        using difference_type = std::ptrdiff_t;
        using pointer = const Message*;
        using reference = const Message&;

        Iterator() = default;

        reference operator*() const { return **at_; }

        pointer operator->() const { return at_->get(); }

        reference operator[](difference_type n) const { return *at_[n]; }

        Iterator& operator++() {
            ++at_;
            return *this;
        }

        Iterator operator++(int) { return Iterator{at_++}; }

        Iterator& operator--() {
            --at_;
            return *this;
        }

        Iterator operator--(int) { return Iterator{at_--}; }

        Iterator& operator+=(difference_type n) {
            at_ += n;
            return *this;
        }

        Iterator& operator-=(difference_type n) {
            at_ -= n;
            return *this;
        }

        friend Iterator operator+(Iterator it, difference_type n) { return it += n; }

        friend Iterator operator+(difference_type n, Iterator it) { return it += n; }

        friend Iterator operator-(Iterator it, difference_type n) { return it -= n; }

        friend difference_type operator-(const Iterator& a, const Iterator& b) {
            return a.at_ - b.at_;
        }

        friend bool operator==(const Iterator& a, const Iterator& b) { return a.at_ == b.at_; }

        friend std::strong_ordering operator<=>(const Iterator& a, const Iterator& b) {
            return a.at_ <=> b.at_;
        }

    private:
        friend class Messages;

        explicit Iterator(Items::const_iterator at) : at_(at) {}

        Items::const_iterator at_{};
    };

    using value_type = Message;
    using const_iterator = Iterator;
    using iterator = Iterator;

    Messages() = default;

    // Implicit, like the vector it stands in for: `.messages = {Message{…}}`, a stored history.
    Messages(std::initializer_list<Message> messages)
        : Messages(messages.begin(), messages.end()) {}

    Messages(std::vector<Message> messages)
        : Messages(std::move_iterator{messages.begin()}, std::move_iterator{messages.end()}) {}

    template <std::input_iterator It>
    Messages(It first, It last) {
        for (; first != last; ++first) {
            push_back(*first);
        }
    }

    [[nodiscard]] std::size_t size() const { return items_.size(); }

    [[nodiscard]] bool empty() const { return items_.empty(); }

    [[nodiscard]] const_iterator begin() const { return const_iterator{items_.begin()}; }

    [[nodiscard]] const_iterator end() const { return const_iterator{items_.end()}; }

    [[nodiscard]] const Message& front() const { return *items_.front(); }

    [[nodiscard]] const Message& back() const { return *items_.back(); }

    [[nodiscard]] const Message& operator[](std::size_t i) const { return *items_[i]; }

    // The message at `i`, to change: a fresh copy that only this list holds until the list is
    // copied again. Look first (operator[]), and edit only what changes.
    [[nodiscard]] Message& edit(std::size_t i) {
        auto copy = std::make_shared<Message>(*items_[i]);
        auto& message = *copy;
        items_[i] = std::move(copy);
        return message;
    }

    // The message at `i` itself, to know it again later: holds() is false once every list it was
    // in dropped or changed it.
    [[nodiscard]] std::weak_ptr<const Message> watch(std::size_t i) const { return items_[i]; }

    [[nodiscard]] bool holds(const std::weak_ptr<const Message>& message) const {
        const auto known = message.lock();
        return known != nullptr && std::ranges::contains(items_, known);
    }

    void clear() { items_.clear(); }

    void reserve(std::size_t n) { items_.reserve(n); }

    void push_back(Message message) {
        items_.push_back(std::make_shared<const Message>(std::move(message)));
    }

    void pop_back() { items_.pop_back(); }

    const_iterator insert(const_iterator at, Message message) {
        return const_iterator{
            items_.insert(at.at_, std::make_shared<const Message>(std::move(message)))};
    }

    const_iterator erase(const_iterator first, const_iterator last) {
        return const_iterator{items_.erase(first.at_, last.at_)};
    }

    // The messages [first, last) of another list, shared with it.
    void append(const_iterator first, const_iterator last) {
        items_.insert(items_.end(), first.at_, last.at_);
    }

    bool operator==(const Messages& other) const {
        return std::ranges::equal(
            items_, other.items_, [](const auto& a, const auto& b) { return a == b || *a == *b; });
    }

private:
    Items items_{};
};

} // namespace lol::provider
