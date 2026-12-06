#include "tool_format.hpp"

#include <algorithm>
#include <cctype>

namespace agy::render {

namespace {

std::string to_lower_ascii(std::string_view s) {
    std::string out;
    out.reserve(s.size());
    for (const char ch : s) {
        out.push_back(static_cast<char>(
            std::tolower(static_cast<unsigned char>(ch))));
    }
    return out;
}

std::string_view trim_view(std::string_view s) noexcept {
    while (!s.empty() && std::isspace(static_cast<unsigned char>(s.front())) != 0) {
        s.remove_prefix(1);
    }
    while (!s.empty() && std::isspace(static_cast<unsigned char>(s.back())) != 0) {
        s.remove_suffix(1);
    }
    return s;
}

std::string capitalize_ascii(std::string_view s) {
    std::string out(s);
    if (!out.empty()) {
        out[0] = static_cast<char>(
            std::toupper(static_cast<unsigned char>(out[0])));
    }
    return out;
}

std::string first_token(std::string_view s) {
    s = trim_view(s);
    std::size_t end = 0;
    while (end < s.size() && s[end] != ' ' && s[end] != '(' && s[end] != ':') {
        ++end;
    }
    return std::string(s.substr(0, end));
}

bool is_generic_target(std::string_view t) noexcept {
    return t == "file" || t == "files" || t == "dir" || t == "dirs" ||
           t == "directory" || t == "directories" || t == "folder" ||
           t == "folders" || t == "path" || t == "workspace" || t == "command" ||
           t == "tool" || t == "test" || t == "binary";
}

ToolVerb verb_from_token(std::string_view raw) noexcept {
    const std::string s = to_lower_ascii(raw);
    if (s == "read" || s == "read_file" || s == "view_file" || s == "open_file" ||
        s == "readfile" || s == "view") {
        return ToolVerb::read;
    }
    if (s == "edit" || s == "replace_file_content" || s == "multi_replace_file_content" ||
        s == "sed_file" || s == "apply_patch" || s == "patch" || s == "str_replace") {
        return ToolVerb::edit;
    }
    if (s == "write" || s == "write_to_file" || s == "write_file" || s == "create_file") {
        return ToolVerb::write;
    }
    if (s == "bash" || s == "run" || s == "run_command" || s == "execute" ||
        s == "shell" || s == "command" || s == "exec") {
        return ToolVerb::bash;
    }
    if (s == "search" || s == "grep" || s == "grep_search" || s == "ripgrep" ||
        s == "find" || s == "glob") {
        return ToolVerb::search;
    }
    if (s == "list" || s == "list_dir" || s == "ls" || s == "find_by_name" ||
        s == "list_files" || s == "tree") {
        return ToolVerb::list;
    }
    return ToolVerb::other;
}

std::string strip_cwd_prefix(std::string_view target, std::string_view cwd) {
    std::string t(target);
    if (!cwd.empty()) {
        if (t == cwd) {
            return ".";
        }
        if (t.size() > cwd.size() && t.compare(0, cwd.size(), cwd) == 0 &&
            t[cwd.size()] == '/') {
            t.erase(0, cwd.size() + 1);
        }
    }
    if (t.rfind("./", 0) == 0) {
        t.erase(0, 2);
    }
    return t;
}

}  // namespace

ToolVerb classify_tool(
    std::string_view name,
    std::string_view title,
    std::string_view kind) noexcept {
    ToolVerb v = verb_from_token(name);
    if (v != ToolVerb::other) {
        return v;
    }
    v = verb_from_token(first_token(title));
    if (v != ToolVerb::other) {
        return v;
    }
    v = verb_from_token(kind);
    if (v != ToolVerb::other) {
        return v;
    }
    return ToolVerb::other;
}

std::string_view tool_verb_label(ToolVerb verb) {
    switch (verb) {
        case ToolVerb::read: return "Read";
        case ToolVerb::edit: return "Edit";
        case ToolVerb::write: return "Write";
        case ToolVerb::bash: return "Bash";
        case ToolVerb::search: return "Search";
        case ToolVerb::list: return "List";
        case ToolVerb::other: break;
    }
    return "Tool";
}

std::string clean_tool_target(
    std::string_view title,
    std::string_view target,
    std::string_view cwd) {
    std::string t = strip_cwd_prefix(trim_view(target), cwd);
    if (!t.empty()) {
        const std::string_view trimmed_title = trim_view(title);
        const std::string title_token = first_token(trimmed_title);
        if (is_generic_target(to_lower_ascii(t)) || t == trimmed_title ||
            t == title_token) {
            return {};
        }
        return t;
    }

    // Derive the target from the title: "Read src/demo.cpp" -> "src/demo.cpp".
    std::string_view rest = trim_view(title);
    const std::string verb_tok = first_token(rest);
    if (!verb_tok.empty()) {
        rest.remove_prefix(std::min(rest.size(), verb_tok.size()));
        rest = trim_view(rest);
    }
    if (rest.size() >= 2 && rest.front() == '(' && rest.back() == ')') {
        rest.remove_prefix(1);
        rest.remove_suffix(1);
        rest = trim_view(rest);
    }
    std::string derived(rest);
    if (derived.empty() || is_generic_target(to_lower_ascii(derived))) {
        return {};
    }
    return strip_cwd_prefix(derived, cwd);
}

ToolDisplay format_tool_display(const ToolInfo& info, std::string_view cwd) {
    ToolDisplay out;
    out.verb = classify_tool(info.name, info.title, info.kind);
    out.target = clean_tool_target(info.title, info.target, cwd);

    if (out.verb == ToolVerb::other) {
        std::string_view raw = trim_view(info.title);
        if (raw.empty()) {
            raw = trim_view(info.name);
        }
        if (raw.empty()) {
            raw = trim_view(info.kind);
        }
        out.verb_label = raw.empty() ? "Tool" : capitalize_ascii(raw);
        out.target = clean_tool_target("", info.target, cwd);
        return out;
    }

    out.verb_label = std::string(tool_verb_label(out.verb));
    return out;
}

std::size_t count_text_lines(std::string_view text) noexcept {
    if (text.empty()) {
        return 0;
    }
    std::size_t lines = 0;
    for (const char ch : text) {
        if (ch == '\n') {
            ++lines;
        }
    }
    if (text.back() != '\n') {
        ++lines;
    }
    return lines;
}

int detect_exit_code(std::string_view text) noexcept {
    for (const std::string_view needle : {"exit status ", "exit code ", "exited with status ",
                                          "exited with code ", "status "}) {
        const std::size_t pos = text.find(needle);
        if (pos == std::string_view::npos) {
            continue;
        }
        std::size_t i = pos + needle.size();
        int value = 0;
        bool any = false;
        while (i < text.size() && text[i] >= '0' && text[i] <= '9') {
            any = true;
            value = value * 10 + (text[i] - '0');
            if (value > 1000000) {
                return -1;
            }
            ++i;
        }
        if (any) {
            return value;
        }
    }
    return -1;
}

}  // namespace agy::render
