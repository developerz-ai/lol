#include "lol/agent/mailbox.hpp"

#include "lol/agent/ports.hpp"

#include <algorithm>
#include <format>

namespace lol::agent {

bool Mailbox::post(Mail mail) {
    {
        std::scoped_lock lock(mu_);
        if (!open_) {
            return false;
        }
        queue_.push_back(std::move(mail));
    }
    wake();
    return true;
}

void Mailbox::set_open(bool open) {
    std::scoped_lock lock(mu_);
    open_ = open;
}

void Mailbox::wake() {
    std::function<void()> waker;
    std::vector<std::weak_ptr<std::function<void()>>> listeners;
    {
        std::scoped_lock lock(mu_);
        waker = waker_;
        listeners = listeners_;
    }
    if (waker) {
        waker();
    }
    for (const auto& listener : listeners) {
        if (const auto held = listener.lock()) {
            (*held)();
        }
    }
}

void Mailbox::on_post(std::function<void()> waker) {
    std::scoped_lock lock(mu_);
    waker_ = std::move(waker);
}

std::shared_ptr<void> Mailbox::listen(std::function<void()> listener) {
    auto hold = std::make_shared<std::function<void()>>(std::move(listener));
    std::scoped_lock lock(mu_);
    std::erase_if(listeners_, [](const auto& gone) { return gone.expired(); });
    listeners_.push_back(hold);
    return hold;
}

std::shared_ptr<void> Mailbox::expect(std::shared_ptr<Mailbox> self) {
    {
        std::scoped_lock lock(self->mu_);
        ++self->expected_;
    }
    auto* box = self.get();
    return {box, [owner = std::move(self)](Mailbox* b) {
                {
                    std::scoped_lock lock(b->mu_);
                    --b->expected_;
                }
                b->wake();
            }};
}

std::size_t Mailbox::expected() const {
    std::scoped_lock lock(mu_);
    return expected_;
}

std::size_t Mailbox::count() const {
    std::scoped_lock lock(mu_);
    return queue_.size();
}

std::size_t Mailbox::count(std::string_view sender) const {
    std::scoped_lock lock(mu_);
    return static_cast<std::size_t>(std::ranges::count(queue_, sender, &Mail::from));
}

bool Mailbox::user_waits() const {
    std::scoped_lock lock(mu_);
    return std::ranges::any_of(queue_,
                               [](const Mail& mail) { return mail.from == "user" && !mail.note; });
}

std::chrono::steady_clock::time_point Mailbox::looked_at() const {
    std::scoped_lock lock(mu_);
    return looked_at_;
}

std::vector<Mail> Mailbox::drain() {
    std::scoped_lock lock(mu_);
    looked_at_ = std::chrono::steady_clock::now();
    std::vector<Mail> out(std::make_move_iterator(queue_.begin()),
                          std::make_move_iterator(queue_.end()));
    queue_.clear();
    return out;
}

void Mailbox::put_back(std::vector<Mail> mail) {
    {
        std::scoped_lock lock(mu_);
        queue_.insert(queue_.begin(),
                      std::make_move_iterator(mail.begin()),
                      std::make_move_iterator(mail.end()));
    }
    wake();
}

bool Mailbox::empty() const {
    std::scoped_lock lock(mu_);
    return queue_.empty();
}

std::shared_ptr<Mailbox> PostOffice::join(std::string name) {
    std::scoped_lock lock(mu_);
    auto& box = boxes_[std::move(name)];
    if (!box) {
        box = std::make_shared<Mailbox>();
    }
    return box;
}

void PostOffice::attach(std::string name, std::shared_ptr<Mailbox> box) {
    std::scoped_lock lock(mu_);
    box->set_open(true);
    boxes_[std::move(name)] = std::move(box);
}

void PostOffice::leave(std::string_view name) {
    std::scoped_lock lock(mu_);
    if (auto it = boxes_.find(name); it != boxes_.end()) {
        it->second->set_open(false);
        boxes_.erase(it);
    }
}

std::shared_ptr<Mailbox> PostOffice::box(std::string_view name) const {
    std::scoped_lock lock(mu_);
    const auto it = boxes_.find(name);
    return it == boxes_.end() ? nullptr : it->second;
}

std::vector<std::string> PostOffice::names() const {
    std::scoped_lock lock(mu_);
    std::vector<std::string> out;
    for (const auto& [name, box] : boxes_) {
        out.push_back(name);
    }
    return out;
}

std::expected<std::string, std::string>
PostOffice::send(std::string_view from, std::string_view to, std::string_view text) {
    if (text.empty()) {
        return std::unexpected("empty message: nothing sent");
    }
    std::vector<std::pair<std::string, std::shared_ptr<Mailbox>>> targets;
    {
        std::scoped_lock lock(mu_);
        if (to == "all") {
            for (const auto& [name, box] : boxes_) {
                if (name != from) {
                    targets.emplace_back(name, box);
                }
            }
        } else if (auto it = boxes_.find(to); it != boxes_.end()) {
            targets.emplace_back(it->first, it->second);
        } else {
            std::string live;
            for (const auto& [name, box] : boxes_) {
                live += live.empty() ? name : ", " + name;
            }
            return std::unexpected(
                std::format("no agent named {}; live: {}", to, live.empty() ? "none" : live));
        }
    }
    std::erase_if(targets, [&](const auto& target) { // one that left since is told of no more
        return !target.second->post(Mail{std::string(from), std::string(text)});
    });
    if (targets.empty()) {
        return std::unexpected(to == "all" ? std::string("no other agent is live: nothing sent")
                                           : std::format("{} has just ended: nothing sent", to));
    }
    observer_.on_mail(from, to, text);
    if (to == "all") {
        return std::format("delivered to {} agents at their next tool boundary", targets.size());
    }
    return std::format("delivered at {}'s next tool boundary", to);
}

std::string render_mail(const Mail& mail) {
    auto out = std::format("<lol-reminder>✉ from {}: {}</lol-reminder>", mail.from, mail.text);
    if (mail.from == "user" && !mail.note) {
        out += "\n<lol-reminder>The user typed that line while you worked: it is part of what they "
               "ask for now, goes on your todo list if you keep one, and gets a one-line "
               "answer.</lol-reminder>";
    }
    return out;
}

} // namespace lol::agent
