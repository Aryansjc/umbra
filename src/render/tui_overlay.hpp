#pragma once

#include <cstddef>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace agy::render {

/// One row in the docked slash-command or `@` file completion popup.
struct CompletionEntry {
    std::string label;
    std::string detail;
    std::string tag;  ///< "local", "server", or "file"
};

/// Docked completion popup above the composer (renderer-agnostic).
class CompletionMenu {
public:
    void set_title(std::string title) { title_ = std::move(title); }
    const std::string& title() const noexcept { return title_; }

    void set_hint(std::string hint) { hint_ = std::move(hint); }
    const std::string& hint() const noexcept { return hint_; }

    /// Replaces the visible rows and resets the selection. Empty entries close
    /// the menu so callers can refresh it on every prompt edit.
    void set_entries(std::vector<CompletionEntry> entries);
    void clear();
    void close();
    bool is_open() const noexcept { return open_; }

    void move_up();
    void move_down();
    std::size_t selected_index() const noexcept { return selected_; }
    const CompletionEntry* selected() const;
    const std::vector<CompletionEntry>& entries() const noexcept { return entries_; }

private:
    std::string title_{"Commands"};
    std::string hint_;
    std::vector<CompletionEntry> entries_;
    std::size_t selected_{0};
    bool open_{false};
};

struct PickerOption {
    std::string value;  ///< Backend-facing id sent when selected.
    std::string label;  ///< Display label.
    std::string detail;
};

/// Centered modal option picker used by zero-argument `/model`, `/effort`,
/// `/mode`, and `/resume`.
class Picker {
public:
    void open(std::string title, std::vector<PickerOption> options,
              std::string current_value = {});
    void close();
    bool is_open() const noexcept { return open_; }

    void move_up();
    void move_down();
    const std::string& title() const noexcept { return title_; }
    const std::string& current_value() const noexcept { return current_; }
    std::size_t selected_index() const noexcept { return selected_; }
    const PickerOption* selected() const;
    const std::vector<PickerOption>& options() const noexcept { return options_; }

private:
    std::string title_;
    std::vector<PickerOption> options_;
    std::string current_;
    std::size_t selected_{0};
    bool open_{false};
};

/// Rank workspace paths against an `@` completion query. Returns at most
/// `limit` indices into `paths`, best match first. Basename prefixes beat
/// full-path prefixes, which beat substring matches. The scan is allocation
/// free apart from the result vector and runs in microseconds for 2,000 paths.
std::vector<std::size_t> rank_path_candidates(
    const std::vector<std::string>& paths,
    std::string_view query,
    std::size_t limit);

}  // namespace agy::render
