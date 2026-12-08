#include "line_editor.hpp"

#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <cstdlib>
#include <filesystem>
#include <fstream>

#include "utf8_width.hpp"

namespace agy::app {

namespace {

void write_stdout(std::string_view data) noexcept {
    std::size_t off = 0;
    while (off < data.size()) {
        const ssize_t n = ::write(STDOUT_FILENO, data.data() + off, data.size() - off);
        if (n > 0) {
            off += static_cast<std::size_t>(n);
        } else if (n < 0 && errno == EINTR) {
            continue;
        } else {
            break;
        }
    }
}

std::size_t prev_utf8_char(std::string_view s, std::size_t pos) noexcept {
    if (pos == 0) {
        return 0;
    }
    --pos;
    while (pos > 0 && (static_cast<unsigned char>(s[pos]) & 0xC0U) == 0x80U) {
        --pos;
    }
    return pos;
}

std::size_t next_utf8_char(std::string_view s, std::size_t pos) noexcept {
    if (pos >= s.size()) {
        return s.size();
    }
    ++pos;
    while (pos < s.size() && (static_cast<unsigned char>(s[pos]) & 0xC0U) == 0x80U) {
        ++pos;
    }
    return pos;
}

bool should_skip_dir(std::string_view name) noexcept {
    return name == ".git" || name == "build" || name == "node_modules" ||
           name == ".cache" || name.rfind("build-", 0) == 0;
}

std::vector<std::string> find_workspace_matches(
    const std::string& cwd,
    std::string_view prefix) {
    namespace fs = std::filesystem;
    std::vector<std::string> matches;
    std::error_code ec;
    const fs::path root = cwd.empty() ? fs::current_path(ec) : fs::path(cwd);
    if (ec) {
        return matches;
    }

    fs::recursive_directory_iterator it(
        root,
        fs::directory_options::skip_permission_denied,
        ec);
    const fs::recursive_directory_iterator end;
    std::size_t visited = 0;
    constexpr std::size_t kMaxVisited = 4000;

    for (; it != end && visited < kMaxVisited; it.increment(ec)) {
        if (ec) {
            ec.clear();
            continue;
        }
        ++visited;
        const fs::path p = it->path();
        const std::string fname = p.filename().string();
        if (it->is_directory(ec)) {
            if (should_skip_dir(fname)) {
                it.disable_recursion_pending();
            }
            continue;
        }
        const fs::path rel = fs::relative(p, root, ec);
        if (ec) {
            continue;
        }
        std::string rel_str = rel.generic_string();
        if (prefix.empty() || rel_str.rfind(prefix, 0) == 0) {
            matches.push_back(std::move(rel_str));
            if (matches.size() >= 64) {
                break;
            }
        }
    }
    std::sort(matches.begin(), matches.end());
    return matches;
}

std::string common_prefix_of(const std::vector<std::string>& items) {
    if (items.empty()) {
        return {};
    }
    std::string pfx = items[0];
    for (std::size_t i = 1; i < items.size(); ++i) {
        std::size_t len = 0;
        const std::size_t cap = std::min(pfx.size(), items[i].size());
        while (len < cap && pfx[len] == items[i][len]) {
            ++len;
        }
        pfx.resize(len);
    }
    return pfx;
}

struct PromptCursorLayout {
    std::size_t total_rows{1};
    std::size_t end_row{0};
    std::size_t cursor_row{0};
    std::size_t cursor_col{0};
};

PromptCursorLayout compute_prompt_layout(
    std::string_view buffer,
    std::size_t target_cursor,
    std::size_t term_cols) noexcept {
    const std::size_t cols = std::max<std::size_t>(4, term_cols);
    PromptCursorLayout layout;
    std::size_t row = 0;
    std::size_t col = 2;  // Width of "❯ "
    bool pending_wrap = false;
    bool captured = false;

    std::size_t pos = 0;
    while (pos < buffer.size()) {
        if (!captured && pos >= target_cursor) {
            layout.cursor_row = row;
            layout.cursor_col = pending_wrap ? (cols - 1) : col;
            captured = true;
        }
        if (buffer[pos] == '\n') {
            ++row;
            col = 2;  // Width of "  " continuation indent
            pending_wrap = false;
            ++pos;
            continue;
        }
        std::size_t w = 0;
        if (buffer[pos] == '\t') {
            w = 1;
            ++pos;
        } else {
            const char32_t cp = core::decode_utf8(buffer, pos);
            w = static_cast<std::size_t>(core::codepoint_display_width(cp));
        }
        if (w == 0) {
            continue;
        }
        if (pending_wrap || col + w > cols) {
            ++row;
            col = 0;
            pending_wrap = false;
        }
        col += w;
        if (col >= cols) {
            pending_wrap = true;
        }
    }
    if (!captured) {
        layout.cursor_row = row;
        layout.cursor_col = pending_wrap ? (cols - 1) : col;
    }
    layout.end_row = row;
    layout.total_rows = row + 1;
    return layout;
}

}  // namespace

std::string default_history_path() {
    const char* xdg = std::getenv("XDG_STATE_HOME");
    if (xdg != nullptr && xdg[0] != '\0') {
        return std::string(xdg) + "/agy-lite/history";
    }
    const char* home = std::getenv("HOME");
    if (home != nullptr && home[0] != '\0') {
        return std::string(home) + "/.local/state/agy-lite/history";
    }
    return {};
}

LineEditor::LineEditor(
    std::string workspace_cwd,
    std::string history_path,
    config::Theme theme,
    std::size_t term_cols,
    bool raw_stdin,
    bool ansi_stdout)
    : cwd_(std::move(workspace_cwd)),
      history_path_(std::move(history_path)),
      theme_(theme),
      term_cols_(std::max<std::size_t>(4, term_cols)),
      raw_stdin_(raw_stdin),
      ansi_stdout_(ansi_stdout) {
    load_history();
}

LineEditor::~LineEditor() {
    if (ansi_stdout_ && rendered_rows_ > 0) {
        erase_prompt_display();
    }
}

void LineEditor::set_term_cols(std::size_t cols) noexcept {
    term_cols_ = std::max<std::size_t>(4, cols);
    if (active_ && ansi_stdout_) {
        redraw();
    }
}

void LineEditor::set_active(bool active) {
    if (active_ == active) {
        return;
    }
    active_ = active;
    if (!ansi_stdout_) {
        return;
    }
    if (active_) {
        redraw();
    } else {
        erase_prompt_display();
    }
}

void LineEditor::clear_buffer() {
    buffer_.clear();
    cursor_ = 0;
    esc_buf_.clear();
    history_pos_ = history_.size();
    saved_draft_.clear();
    if (active_ && ansi_stdout_) {
        redraw();
    }
}

void LineEditor::hide_prompt() {
    if (ansi_stdout_) {
        erase_prompt_display();
    }
}

void LineEditor::erase_prompt_display() {
    if (!ansi_stdout_ || rendered_rows_ == 0) {
        rendered_rows_ = 0;
        cursor_row_ = 0;
        return;
    }
    std::string seq = "\r";
    if (cursor_row_ > 0) {
        seq.append("\x1b[");
        seq.append(std::to_string(cursor_row_));
        seq.append("A");
    }
    seq.append("\x1b[J");
    write_stdout(seq);
    rendered_rows_ = 0;
    cursor_row_ = 0;
}

void LineEditor::redraw() {
    if (!ansi_stdout_) {
        return;
    }
    erase_prompt_display();
    std::string out;
    out.append(theme_.accent);
    out.append(theme_.bold);
    out.append("❯ ");
    out.append(theme_.reset);

    for (char ch : buffer_) {
        if (ch == '\n') {
            out.append("\n  ");
        } else if (ch == '\t') {
            out.push_back(' ');
        } else {
            out.push_back(ch);
        }
    }

    const PromptCursorLayout layout = compute_prompt_layout(buffer_, cursor_, term_cols_);
    rendered_rows_ = layout.total_rows;
    cursor_row_ = layout.cursor_row;

    write_stdout(out);
    if (cursor_ < buffer_.size()) {
        std::string move;
        if (layout.end_row > layout.cursor_row) {
            move.append("\x1b[");
            move.append(std::to_string(layout.end_row - layout.cursor_row));
            move.append("A");
        }
        move.push_back('\r');
        if (layout.cursor_col > 0) {
            move.append("\x1b[");
            move.append(std::to_string(layout.cursor_col));
            move.append("C");
        }
        write_stdout(move);
    }
}

void LineEditor::load_history() {
    if (history_path_.empty()) {
        return;
    }
    std::ifstream ifs(history_path_);
    if (!ifs.is_open()) {
        return;
    }
    std::string line;
    while (std::getline(ifs, line)) {
        if (!line.empty()) {
            history_.push_back(std::move(line));
            if (history_.size() > kMaxHistory) {
                history_.erase(history_.begin());
            }
        }
    }
    history_pos_ = history_.size();
}

void LineEditor::save_history_entry(std::string_view entry) {
    if (entry.empty()) {
        return;
    }
    std::string flat;
    flat.reserve(entry.size());
    for (char ch : entry) {
        if (ch == '\n') {
            flat.append(" ");
        } else if (ch != '\r') {
            flat.push_back(ch);
        }
    }
    if (flat.empty()) {
        return;
    }
    if (!history_.empty() && history_.back() == flat) {
        history_pos_ = history_.size();
        return;
    }
    history_.push_back(std::move(flat));
    if (history_.size() > kMaxHistory) {
        history_.erase(
            history_.begin(),
            history_.begin() + static_cast<std::ptrdiff_t>(history_.size() - kMaxHistory));
    }
    history_pos_ = history_.size();

    if (history_path_.empty()) {
        return;
    }
    std::error_code ec;
    const std::filesystem::path p(history_path_);
    if (p.has_parent_path()) {
        std::filesystem::create_directories(p.parent_path(), ec);
    }
    std::ofstream ofs(history_path_, std::ios::trunc);
    if (ofs.is_open()) {
        for (const auto& h : history_) {
            ofs << h << '\n';
        }
    }
}

void LineEditor::move_word_back() {
    while (cursor_ > 0 && buffer_[cursor_ - 1] == ' ') {
        --cursor_;
    }
    while (cursor_ > 0 && buffer_[cursor_ - 1] != ' ') {
        cursor_ = prev_utf8_char(buffer_, cursor_);
    }
}

void LineEditor::delete_word_back() {
    const std::size_t old_cursor = cursor_;
    move_word_back();
    if (cursor_ < old_cursor) {
        buffer_.erase(cursor_, old_cursor - cursor_);
    }
}

void LineEditor::try_at_completion() {
    const std::size_t at_pos = buffer_.rfind('@', cursor_);
    if (at_pos == std::string::npos) {
        return;
    }
    if (at_pos > 0 && buffer_[at_pos - 1] != ' ' && buffer_[at_pos - 1] != '\n') {
        return;
    }
    const std::string_view token =
        std::string_view(buffer_).substr(at_pos + 1, cursor_ - (at_pos + 1));
    if (token.find(' ') != std::string_view::npos) {
        return;
    }
    const auto matches = find_workspace_matches(cwd_, token);
    if (matches.empty()) {
        return;
    }
    if (matches.size() == 1) {
        const std::string replacement = matches[0] + " ";
        buffer_.replace(at_pos + 1, cursor_ - (at_pos + 1), replacement);
        cursor_ = at_pos + 1 + replacement.size();
        redraw();
        return;
    }
    const std::string common = common_prefix_of(matches);
    if (common.size() > token.size()) {
        buffer_.replace(at_pos + 1, cursor_ - (at_pos + 1), common);
        cursor_ = at_pos + 1 + common.size();
        redraw();
        return;
    }
    if (!ansi_stdout_) {
        return;
    }
    erase_prompt_display();
    std::string hint;
    hint.append(theme_.muted);
    const std::size_t show = std::min<std::size_t>(matches.size(), 8);
    for (std::size_t i = 0; i < show; ++i) {
        if (i > 0) hint.append("  ");
        hint.append("@");
        hint.append(matches[i]);
    }
    if (matches.size() > show) {
        hint.append("  …");
    }
    hint.append(theme_.reset);
    hint.push_back('\n');
    write_stdout(hint);
    redraw();
}

void LineEditor::handle_escape_sequence(std::string_view seq) {
    if (seq == "\x1b\r" || seq == "\x1b\n") {
        buffer_.insert(cursor_, 1, '\n');
        ++cursor_;
        redraw();
        return;
    }
    if (seq == "\x1b[D" || seq == "\x1bOD") {
        cursor_ = prev_utf8_char(buffer_, cursor_);
        redraw();
    } else if (seq == "\x1b[C" || seq == "\x1bOC") {
        cursor_ = next_utf8_char(buffer_, cursor_);
        redraw();
    } else if (seq == "\x1b[H" || seq == "\x1b[1~" || seq == "\x1bOH") {
        cursor_ = 0;
        redraw();
    } else if (seq == "\x1b[F" || seq == "\x1b[4~" || seq == "\x1bOF") {
        cursor_ = buffer_.size();
        redraw();
    } else if (seq == "\x1b[3~") {
        if (cursor_ < buffer_.size()) {
            const std::size_t nxt = next_utf8_char(buffer_, cursor_);
            buffer_.erase(cursor_, nxt - cursor_);
            redraw();
        }
    } else if (seq == "\x1b[A" || seq == "\x1bOA") {
        if (!history_.empty() && history_pos_ > 0) {
            if (history_pos_ == history_.size()) {
                saved_draft_ = buffer_;
            }
            --history_pos_;
            buffer_ = history_[history_pos_];
            cursor_ = buffer_.size();
            redraw();
        }
    } else if (seq == "\x1b[B" || seq == "\x1bOB") {
        if (history_pos_ < history_.size()) {
            ++history_pos_;
            buffer_ = (history_pos_ == history_.size()) ? saved_draft_ : history_[history_pos_];
            cursor_ = buffer_.size();
            redraw();
        }
    }
}

EditorAction LineEditor::feed_bytes(std::string_view bytes) {
    if (!raw_stdin_) {
        pipe_partial_.append(bytes);
        const std::size_t nl = pipe_partial_.find('\n');
        if (nl != std::string::npos) {
            std::string line = pipe_partial_.substr(0, nl);
            pipe_partial_.erase(0, nl + 1);
            if (!line.empty() && line.back() == '\r') {
                line.pop_back();
            }
            return {EditorActionKind::submit, std::move(line)};
        }
        return {};
    }

    bool dirty = false;
    auto flush_redraw = [&]() {
        if (dirty) {
            redraw();
            dirty = false;
        }
    };

    for (std::size_t idx = 0; idx < bytes.size(); ++idx) {
        const char ch = bytes[idx];
        if (!esc_buf_.empty()) {
            esc_buf_.push_back(ch);
            if (esc_buf_.size() == 2) {
                if (ch == '\r' || ch == '\n') {
                    flush_redraw();
                    const std::string seq = std::move(esc_buf_);
                    esc_buf_.clear();
                    handle_escape_sequence(seq);
                    continue;
                }
                if (ch != '[' && ch != 'O') {
                    // Lone ESC followed by ordinary input: discard ESC and process `ch`.
                    esc_buf_.clear();
                } else {
                    continue;
                }
            } else {
                if ((ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z') || ch == '~') {
                    flush_redraw();
                    const std::string seq = std::move(esc_buf_);
                    esc_buf_.clear();
                    handle_escape_sequence(seq);
                } else if (esc_buf_.size() > 16) {
                    esc_buf_.clear();
                }
                continue;
            }
        }

        const auto u = static_cast<unsigned char>(ch);
        if (ch == '\x1b') {
            if (idx + 1 == bytes.size() && bytes.size() == 1) {
                // Lone Esc keypress alone: ignore cleanly without trapping next key.
                continue;
            }
            esc_buf_.push_back(ch);
            continue;
        }
        if (ch == '\x03') {  // Ctrl+C
            flush_redraw();
            return {EditorActionKind::sigint, {}};
        }
        if (ch == '\x04') {  // Ctrl+D
            if (buffer_.empty()) {
                erase_prompt_display();
                return {EditorActionKind::eof_exit, {}};
            }
            if (cursor_ < buffer_.size()) {
                const std::size_t nxt = next_utf8_char(buffer_, cursor_);
                buffer_.erase(cursor_, nxt - cursor_);
                dirty = true;
            }
            continue;
        }
        if (ch == '\x0F') {  // Ctrl+O
            erase_prompt_display();
            return {EditorActionKind::expand_latest, {}};
        }
        if (ch == '\x01') {  // Ctrl+A
            cursor_ = 0;
            dirty = true;
            continue;
        }
        if (ch == '\x05') {  // Ctrl+E
            cursor_ = buffer_.size();
            dirty = true;
            continue;
        }
        if (ch == '\x15') {  // Ctrl+U
            buffer_.erase(0, cursor_);
            cursor_ = 0;
            dirty = true;
            continue;
        }
        if (ch == '\x0B') {  // Ctrl+K
            buffer_.erase(cursor_);
            dirty = true;
            continue;
        }
        if (ch == '\x17') {  // Ctrl+W
            delete_word_back();
            dirty = true;
            continue;
        }
        if (ch == '\t') {
            flush_redraw();
            try_at_completion();
            continue;
        }
        if (ch == '\x7f' || ch == '\x08') {  // Backspace
            if (cursor_ > 0) {
                const std::size_t prev = prev_utf8_char(buffer_, cursor_);
                buffer_.erase(prev, cursor_ - prev);
                cursor_ = prev;
                dirty = true;
            }
            continue;
        }
        if (ch == '\r' || ch == '\n') {
            if (!buffer_.empty() && buffer_.back() == '\\') {
                buffer_.back() = '\n';
                cursor_ = buffer_.size();
                dirty = true;
                continue;
            }
            std::string submitted = std::move(buffer_);
            buffer_.clear();
            cursor_ = 0;
            saved_draft_.clear();
            erase_prompt_display();
            save_history_entry(submitted);
            return {EditorActionKind::submit, std::move(submitted)};
        }
        if (u >= 0x20U) {
            buffer_.insert(cursor_, 1, ch);
            ++cursor_;
            dirty = true;
        }
    }
    flush_redraw();
    return {};
}

EditorAction LineEditor::flush_piped_tail() {
    if (pipe_partial_.empty()) {
        return {};
    }
    std::string line = std::move(pipe_partial_);
    pipe_partial_.clear();
    if (!line.empty() && line.back() == '\r') {
        line.pop_back();
    }
    if (line.empty()) {
        return {};
    }
    return {EditorActionKind::submit, std::move(line)};
}

}  // namespace agy::app
