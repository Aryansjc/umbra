#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "theme.hpp"

namespace agy::app {

enum class EditorActionKind : std::uint8_t {
    none,
    submit,
    expand_latest,
    sigint,
    eof_exit
};

struct EditorAction {
    EditorActionKind kind{EditorActionKind::none};
    std::string text;
};

/// Raw-mode / piped line editor with 500-entry persisted history, multiline, Ctrl+O, and @file completion.
class LineEditor {
public:
    static constexpr std::size_t kMaxHistory = 500;

    LineEditor(
        std::string workspace_cwd,
        std::string history_path,
        config::Theme theme,
        std::size_t term_cols,
        bool raw_stdin,
        bool ansi_stdout);
    ~LineEditor();

    LineEditor(const LineEditor&) = delete;
    LineEditor& operator=(const LineEditor&) = delete;
    LineEditor(LineEditor&&) = delete;
    LineEditor& operator=(LineEditor&&) = delete;

    void set_term_cols(std::size_t cols) noexcept;
    void set_active(bool active);
    bool is_active() const noexcept { return active_; }
    bool has_text() const noexcept { return !buffer_.empty(); }

    void clear_buffer();
    void redraw();
    void hide_prompt();

    EditorAction feed_bytes(std::string_view bytes);
    EditorAction flush_piped_tail();

private:
    void load_history();
    void save_history_entry(std::string_view entry);
    void handle_escape_sequence(std::string_view seq);
    void try_at_completion();
    void move_word_back();
    void delete_word_back();
    void erase_prompt_display();

    std::string cwd_;
    std::string history_path_;
    config::Theme theme_;
    std::size_t term_cols_{80};
    bool raw_stdin_{false};
    bool ansi_stdout_{false};
    bool active_{false};

    std::string buffer_;
    std::size_t cursor_{0};  // Byte offset in buffer_
    std::string esc_buf_;
    std::string pipe_partial_;

    std::vector<std::string> history_;
    std::size_t history_pos_{0};
    std::string saved_draft_;

    std::size_t rendered_rows_{0};
    std::size_t cursor_row_{0};
};

std::string default_history_path();

}  // namespace agy::app
