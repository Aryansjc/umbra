#pragma once

#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

namespace agy::render {

struct PaletteEntry {
    std::string label;
    std::string detail;
    std::string action_id;
    std::string category;
};

/// Case-insensitive subsequence score. Higher is better; -1 means no match.
int fuzzy_score(std::string_view query, std::string_view candidate);

/// Centered Ctrl+P command palette model (renderer-agnostic).
class CommandPalette {
public:
    void add(PaletteEntry entry);
    void clear_entries();

    void open();
    void close();
    bool is_open() const noexcept { return open_; }

    void set_query(std::string query);
    const std::string& query() const noexcept { return query_; }
    void append_query(std::string_view text);
    void backspace();

    void move_up();
    void move_down();
    const PaletteEntry* selected() const;
    std::size_t selected_index() const noexcept { return selected_; }

    /// Filtered entries, best score first; original order breaks ties.
    const std::vector<PaletteEntry>& filtered() const noexcept { return filtered_; }

private:
    void refilter();

    std::vector<PaletteEntry> entries_;
    std::vector<PaletteEntry> filtered_;
    std::string query_;
    std::size_t selected_{0};
    bool open_{false};
};

}  // namespace agy::render
