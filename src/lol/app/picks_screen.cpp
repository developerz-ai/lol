#include "lol/app/picks_screen.hpp"

#include <boost/asio/steady_timer.hpp>
#include <boost/asio/this_coro.hpp>
#include <boost/asio/use_awaitable.hpp>

#include <algorithm>
#include <cstdlib>
#include <iterator>
#include <utility>

namespace lol::app {

namespace {

constexpr std::chrono::milliseconds kPoll{50}; // how soon the run goes on after an answer

// How long the picks wait for a key.
std::chrono::seconds patience() {
    // NOLINTNEXTLINE(concurrency-mt-unsafe): lol never sets its environment
    static const char* const set = std::getenv("LOL_TEST_PICKS_S");
    return std::chrono::seconds{set == nullptr ? 60 : std::strtol(set, nullptr, 10)};
}

} // namespace

// The picks on the screen. They leave it however the wait ends: an answer, or an Esc, which ends
// it by throwing.
class PicksScreen::Shown {
public:
    Shown(PicksScreen& screen, std::vector<ui::Pick> picks, bool waits) : screen_(screen) {
        {
            const std::scoped_lock lock(screen_.mutex_);
            screen_.form_.emplace(std::move(picks));
            screen_.begun_ = screen_.typing_;
            screen_.seen_ = false;
            screen_.waits_ = waits;
            screen_.wait_again_locked();
        }
        screen_.deps_.changed();
    }

    ~Shown() {
        {
            const std::scoped_lock lock(screen_.mutex_);
            screen_.form_.reset();
        }
        screen_.deps_.changed();
    }

    Shown(const Shown&) = delete;
    Shown& operator=(const Shown&) = delete;
    Shown(Shown&&) = delete;
    Shown& operator=(Shown&&) = delete;

    // The picks once they are settled.
    [[nodiscard]] std::optional<std::vector<ui::Pick>> settled() const {
        const std::scoped_lock lock(screen_.mutex_);
        const auto& form = screen_.form_;
        const auto& until = screen_.until_;
        if (!form || (!form->accepted() && (!until || std::chrono::steady_clock::now() < *until))) {
            return std::nullopt;
        }
        return form->picks();
    }

private:
    PicksScreen& screen_;
};

void PicksScreen::wait_again_locked() {
    until_ = waits_ ? std::nullopt : std::optional{std::chrono::steady_clock::now() + patience()};
    until_by_clock_ = std::chrono::system_clock::now() + patience();
}

boost::asio::awaitable<std::vector<agent::Decision>>
PicksScreen::ask(std::vector<agent::Question> questions, bool waits) {
    std::vector<ui::Pick> picks;
    for (const auto& q : questions) {
        picks.push_back(
            {.question = deps_.clean(q.text), .options = {}, .why = deps_.clean(q.why)});
        std::ranges::transform(q.options, std::back_inserter(picks.back().options), deps_.clean);
    }
    const Shown shown(*this, std::move(picks), waits);
    boost::asio::steady_timer timer(co_await boost::asio::this_coro::executor);
    for (;;) {
        if (const auto settled = shown.settled()) {
            std::vector<agent::Decision> out;
            for (std::size_t i = 0; i < settled->size(); ++i) {
                const auto& p = (*settled)[i];
                out.push_back({.question = std::move(questions[i].text),
                               .answer = p.own.empty() ? questions[i].options.at(p.chosen) : p.own,
                               .by_user = p.touched});
            }
            co_return out;
        }
        timer.expires_after(kPoll);
        co_await timer.async_wait(boost::asio::use_awaitable);
    }
}

bool PicksScreen::key(ui::PicksKey key) {
    {
        const std::scoped_lock lock(mutex_);
        if (!form_) {
            return false;
        }
        if (form_->key(key)) {
            wait_again_locked();
        }
    }
    deps_.changed();
    return true;
}

bool PicksScreen::answer(const std::string& line, bool elsewhere) {
    {
        const std::scoped_lock lock(mutex_);
        if (!form_ || (!elsewhere && (std::exchange(begun_, false) || !seen_))) {
            return false;
        }
        form_->answer(line);
        wait_again_locked();
    }
    deps_.changed();
    return true;
}

bool PicksScreen::choose(std::span<const std::size_t> options) {
    {
        const std::scoped_lock lock(mutex_);
        if (!form_ || !form_->choose(options)) {
            return false;
        }
    }
    deps_.changed();
    return true;
}

void PicksScreen::typing(std::string_view input) {
    const std::scoped_lock lock(mutex_);
    typing_ = !input.empty();
    if (!typing_) {
        begun_ = false; // the line begun before the picks is sent or gone
    }
    wait_again_locked();
}

std::size_t PicksScreen::waiting() const {
    const std::scoped_lock lock(mutex_);
    return form_ ? form_->picks().size() : 0;
}

std::optional<PicksScreen::Open> PicksScreen::open() const {
    const std::scoped_lock lock(mutex_);
    if (!form_) {
        return std::nullopt;
    }
    Open out;
    for (const auto& pick : form_->picks()) {
        out.questions.push_back({.text = pick.question, .options = pick.options, .why = pick.why});
    }
    if (until_) {
        out.until = until_by_clock_;
    }
    return out;
}

std::vector<std::string>
PicksScreen::render(std::size_t width, std::size_t rows, const ui::Style& style) {
    const std::scoped_lock lock(mutex_);
    if (!form_) {
        return {};
    }
    const auto left = until_.transform([](auto until) {
        return std::chrono::ceil<std::chrono::seconds>(until - std::chrono::steady_clock::now());
    });
    auto shown = form_->render(width, rows, left, style);
    seen_ = !shown.empty();
    return shown;
}

} // namespace lol::app
