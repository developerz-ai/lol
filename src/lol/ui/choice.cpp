#include "lol/ui/choice.hpp"

#include "lol/ui/format.hpp"
#include "lol/ui/text.hpp"

#include <algorithm>
#include <chrono>
#include <utility>

namespace lol::ui {

namespace {

constexpr std::chrono::milliseconds kKeyWait{100}; // a resize shows this soon

} // namespace

Choice::Choice(std::string title, Ends ends, std::vector<Option> options, std::size_t at)
    : title_(std::move(title))
    , ends_(std::move(ends))
    , options_(std::move(options))
    , at_(std::min(at, options_.size() - 1)) {
}

FormState Choice::key(const Key& key) {
    switch (key.kind) {
    case KeyKind::left:
    case KeyKind::up:
        at_ -= at_ > 0 ? 1UZ : 0UZ;
        return FormState::open;
    case KeyKind::right:
    case KeyKind::down:
    case KeyKind::tab:
        at_ += at_ + 1 < options_.size() ? 1UZ : 0UZ;
        return FormState::open;
    case KeyKind::enter:
        return FormState::done;
    case KeyKind::esc:
    case KeyKind::ctrl_c:
    case KeyKind::ctrl_d:
        return FormState::cancelled;
    case KeyKind::text:
    case KeyKind::pasted:
    case KeyKind::backspace:
    case KeyKind::cursor:
    case KeyKind::other:
        return FormState::open;
    }
    return FormState::open;
}

std::vector<std::string> Choice::render(std::size_t width, const Style& style) const {
    constexpr std::size_t kLeft = 3;
    constexpr std::size_t kGap = 4;
    const auto row = [width](std::string_view text) { return text::truncate(text, width); };
    std::string words(kLeft, ' ');
    std::size_t cols = kLeft; // of the words so far
    std::size_t mark = 0;     // the column the slider stands at
    for (std::size_t i = 0; i < options_.size(); ++i) {
        const auto& word = options_[i].word;
        if (i > 0) {
            words += std::string(kGap, ' ');
            cols += kGap;
        }
        if (i == at_) {
            mark = cols + ((text::width(word) - 1) / 2);
        }
        words += i == at_ ? style.paint(Tone::bold, word) : style.paint(Tone::dim, word);
        cols += text::width(word);
    }
    std::vector<std::string> out{style.paint(Tone::bold, row(" " + show::one_line(title_)))};
    if (cols <= width) {
        const auto between = text::width(ends_.left) + text::width(ends_.right);
        if (between > 0 && between < cols - kLeft) {
            out.push_back(style.paint(Tone::dim,
                                      std::string(kLeft, ' ') + ends_.left +
                                          std::string(cols - kLeft - between, ' ') + ends_.right));
        }
        out.push_back(std::string(kLeft, ' ') +
                      style.paint(Tone::dim, text::repeat("─", mark - kLeft)) +
                      style.paint(Tone::cyan, "▲") +
                      style.paint(Tone::dim, text::repeat("─", cols - mark - 1)));
        out.push_back(std::move(words));
    } else { // a narrow window
        out.push_back(row(std::string(kLeft, ' ') + "◂ " + options_[at_].word + " ▸"));
    }
    out.push_back(row(std::string(kLeft, ' ') + text::sanitize(options_[at_].means)));
    out.push_back(style.paint(Tone::dim, row(" ←/→ choose · Enter takes it · Esc leaves it")));
    return out;
}

std::expected<std::size_t, Error> run_choice(Screen& screen,
                                             KeySource& keys,
                                             Choice& choice,
                                             const Style& style,
                                             const std::function<bool()>& give_way) {
    const auto cancelled = [] {
        return std::unexpected(
            Error{.code = Code::cancelled, .message = "nothing picked", .fix = ""});
    };
    while (true) {
        if (give_way && give_way()) {
            return cancelled();
        }
        screen.set_frame(choice.render(screen.size().cols, style));
        if (auto painted = screen.paint_now(); !painted) {
            return std::unexpected(std::move(painted.error()));
        }
        auto got = keys.read(kKeyWait);
        if (!got) {
            return std::unexpected(std::move(got.error()));
        }
        for (const auto& key : *got) {
            if (key.kind == KeyKind::cursor) {
                screen.cursor_at(key.ch);
                continue;
            }
            const auto state = choice.key(key);
            if (state == FormState::done) {
                return choice.at();
            }
            if (state == FormState::cancelled) {
                return cancelled();
            }
        }
    }
}

} // namespace lol::ui
