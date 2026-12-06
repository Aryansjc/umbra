#include "command_palette.hpp"

#include <algorithm>
#include <cctype>
#include <tuple>

namespace agy::render {

namespace {

char lower(char c) { return static_cast<char>(std::tolower(static_cast<unsigned char>(c))); }

bool is_word_start(std::string_view text, std::size_t index) {
    if (index == 0) {
        return true;
    }
    const char prev = text[index - 1];
    return std::isspace(static_cast<unsigned char>(prev)) != 0 || prev == '/' ||
           prev == '-' || prev == '_' || prev == '.';
}

}  // namespace

int fuzzy_score(std::string_view query, std::string_view candidate) {
    if (query.empty()) {
        return 0;
    }
    std::size_t qi = 0;
    int score = 0;
    std::size_t last_match = 0;
    bool have_last = false;
    for (std::size_t ci = 0; ci < candidate.size() && qi < query.size(); ++ci) {
        if (lower(candidate[ci]) != lower(query[qi])) {
            continue;
        }
        score += 10;
        if (is_word_start(candidate, ci)) {
            score += 12;
        }
        if (have_last && ci == last_match + 1) {
            score += 6;
        }
        if (have_last) {
            score -= static_cast<int>(std::min<std::size_t>(ci - last_match - 1, 8));
        }
        last_match = ci;
        have_last = true;
        ++qi;
    }
    if (qi != query.size()) {
        return -1;
    }
    // Prefer shorter, more relevant labels.
    score -= static_cast<int>(std::min<std::size_t>(candidate.size(), 80) / 4);
    return score;
}

void CommandPalette::add(PaletteEntry entry) {
    entries_.push_back(std::move(entry));
    refilter();
}

void CommandPalette::clear_entries() {
    entries_.clear();
    filtered_.clear();
    selected_ = 0;
}

void CommandPalette::open() {
    open_ = true;
    selected_ = 0;
    refilter();
}

void CommandPalette::close() {
    open_ = false;
    query_.clear();
    selected_ = 0;
    refilter();
}

void CommandPalette::set_query(std::string query) {
    query_ = std::move(query);
    selected_ = 0;
    refilter();
}

void CommandPalette::append_query(std::string_view text) {
    query_.append(text);
    selected_ = 0;
    refilter();
}

void CommandPalette::backspace() {
    if (!query_.empty()) {
        query_.pop_back();
        selected_ = 0;
        refilter();
    }
}

void CommandPalette::move_up() {
    if (filtered_.empty()) {
        selected_ = 0;
        return;
    }
    selected_ = (selected_ == 0) ? filtered_.size() - 1 : selected_ - 1;
}

void CommandPalette::move_down() {
    if (filtered_.empty()) {
        selected_ = 0;
        return;
    }
    selected_ = (selected_ + 1) % filtered_.size();
}

const PaletteEntry* CommandPalette::selected() const {
    if (!open_ || filtered_.empty() || selected_ >= filtered_.size()) {
        return nullptr;
    }
    return &filtered_[selected_];
}

void CommandPalette::refilter() {
    filtered_.clear();
    if (query_.empty()) {
        filtered_ = entries_;
        return;
    }
    struct Scored {
        int score;
        std::size_t order;
        const PaletteEntry* entry;
    };
    std::vector<Scored> scored;
    for (std::size_t i = 0; i < entries_.size(); ++i) {
        const std::string haystack = entries_[i].label + " " + entries_[i].detail + " " +
                                     entries_[i].category;
        const int score = std::max(
            fuzzy_score(query_, haystack),
            fuzzy_score(query_, entries_[i].label));
        if (score >= 0) {
            scored.push_back(Scored{score, i, &entries_[i]});
        }
    }
    std::stable_sort(scored.begin(), scored.end(), [](const Scored& a, const Scored& b) {
        if (a.score != b.score) {
            return a.score > b.score;
        }
        return a.order < b.order;
    });
    filtered_.reserve(scored.size());
    for (const auto& item : scored) {
        filtered_.push_back(*item.entry);
    }
}

}  // namespace agy::render
