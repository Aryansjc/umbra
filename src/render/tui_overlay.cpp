#include "tui_overlay.hpp"

#include <algorithm>
#include <cctype>

namespace agy::render {

namespace {

char lower_ascii(char c) noexcept {
    if (c >= 'A' && c <= 'Z') {
        return static_cast<char>(c - 'A' + 'a');
    }
    return c;
}

bool starts_with_ci(std::string_view text, std::string_view prefix) noexcept {
    if (prefix.size() > text.size()) {
        return false;
    }
    for (std::size_t i = 0; i < prefix.size(); ++i) {
        if (lower_ascii(text[i]) != lower_ascii(prefix[i])) {
            return false;
        }
    }
    return true;
}

bool contains_ci(std::string_view text, std::string_view needle) noexcept {
    if (needle.empty()) {
        return true;
    }
    if (needle.size() > text.size()) {
        return false;
    }
    const std::size_t last = text.size() - needle.size();
    for (std::size_t start = 0; start <= last; ++start) {
        bool match = true;
        for (std::size_t i = 0; i < needle.size(); ++i) {
            if (lower_ascii(text[start + i]) != lower_ascii(needle[i])) {
                match = false;
                break;
            }
        }
        if (match) {
            return true;
        }
    }
    return false;
}

std::string_view basename_of(std::string_view path) noexcept {
    const std::size_t slash = path.rfind('/');
    return slash == std::string_view::npos ? path : path.substr(slash + 1);
}

int path_score(std::string_view path, std::string_view query) noexcept {
    const std::string_view base = basename_of(path);
    if (starts_with_ci(base, query)) {
        return 4;
    }
    if (starts_with_ci(path, query)) {
        return 3;
    }
    if (contains_ci(base, query)) {
        return 2;
    }
    if (contains_ci(path, query)) {
        return 1;
    }
    return -1;
}

}  // namespace

void CompletionMenu::set_entries(std::vector<CompletionEntry> entries) {
    entries_ = std::move(entries);
    selected_ = 0;
    open_ = !entries_.empty();
}

void CompletionMenu::clear() {
    entries_.clear();
    selected_ = 0;
    open_ = false;
}

void CompletionMenu::close() { open_ = false; }

void CompletionMenu::move_up() {
    if (entries_.empty()) {
        selected_ = 0;
        return;
    }
    selected_ = (selected_ == 0) ? entries_.size() - 1 : selected_ - 1;
}

void CompletionMenu::move_down() {
    if (entries_.empty()) {
        selected_ = 0;
        return;
    }
    selected_ = (selected_ + 1) % entries_.size();
}

const CompletionEntry* CompletionMenu::selected() const {
    if (!open_ || selected_ >= entries_.size()) {
        return nullptr;
    }
    return &entries_[selected_];
}

void Picker::open(std::string title, std::vector<PickerOption> options,
                  std::string current_value) {
    title_ = std::move(title);
    options_ = std::move(options);
    current_ = std::move(current_value);
    selected_ = 0;
    for (std::size_t i = 0; i < options_.size(); ++i) {
        if (options_[i].value == current_) {
            selected_ = i;
            break;
        }
    }
    open_ = !options_.empty();
}

void Picker::close() {
    open_ = false;
    selected_ = 0;
}

void Picker::move_up() {
    if (options_.empty()) {
        selected_ = 0;
        return;
    }
    selected_ = (selected_ == 0) ? options_.size() - 1 : selected_ - 1;
}

void Picker::move_down() {
    if (options_.empty()) {
        selected_ = 0;
        return;
    }
    selected_ = (selected_ + 1) % options_.size();
}

const PickerOption* Picker::selected() const {
    if (!open_ || selected_ >= options_.size()) {
        return nullptr;
    }
    return &options_[selected_];
}

std::vector<std::size_t> rank_path_candidates(
    const std::vector<std::string>& paths,
    std::string_view query,
    std::size_t limit) {
    std::vector<std::size_t> out;
    if (limit == 0 || paths.empty()) {
        return out;
    }
    if (query.empty()) {
        const std::size_t count = std::min(limit, paths.size());
        out.reserve(count);
        for (std::size_t i = 0; i < count; ++i) {
            out.push_back(i);
        }
        return out;
    }

    struct Candidate {
        int score;
        std::size_t index;
    };
    std::vector<Candidate> candidates;
    candidates.reserve(paths.size());
    for (std::size_t i = 0; i < paths.size(); ++i) {
        const int score = path_score(paths[i], query);
        if (score >= 0) {
            candidates.push_back(Candidate{score, i});
        }
    }
    std::sort(candidates.begin(), candidates.end(),
              [&](const Candidate& a, const Candidate& b) {
                  if (a.score != b.score) {
                      return a.score > b.score;
                  }
                  if (paths[a.index].size() != paths[b.index].size()) {
                      return paths[a.index].size() < paths[b.index].size();
                  }
                  return a.index < b.index;
              });
    const std::size_t count = std::min(limit, candidates.size());
    out.reserve(count);
    for (std::size_t i = 0; i < count; ++i) {
        out.push_back(candidates[i].index);
    }
    return out;
}

}  // namespace agy::render
