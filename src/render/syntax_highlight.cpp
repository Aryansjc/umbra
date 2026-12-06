#include "syntax_highlight.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstring>
#include <string>
#include <string_view>

namespace agy::render {

namespace {

using TokenList = std::vector<StyledToken>;

template <std::size_t N>
bool contains_word(const std::array<std::string_view, N>& words, std::string_view word) {
    for (const std::string_view w : words) {
        if (!w.empty() && w == word) {
            return true;
        }
    }
    return false;
}

constexpr std::array<std::string_view, 96> kCppKeywords{{
    "alignas", "alignof", "and", "asm", "auto", "bool", "break", "case", "catch",
    "char", "class", "concept", "const", "constexpr", "consteval", "constinit",
    "const_cast", "continue", "co_await", "co_return", "co_yield", "decltype",
    "default", "delete", "do", "double", "dynamic_cast", "else", "enum",
    "explicit", "export", "extern", "false", "float", "for", "friend", "goto",
    "if", "inline", "int", "long", "mutable", "namespace", "new", "noexcept",
    "nullptr", "operator", "or", "private", "protected", "public", "register",
    "reinterpret_cast", "requires", "return", "short", "signed", "sizeof",
    "static", "static_assert", "static_cast", "struct", "switch", "template",
    "this", "thread_local", "throw", "true", "try", "typedef", "typeid",
    "typename", "union", "unsigned", "using", "virtual", "void", "volatile",
}};

constexpr std::array<std::string_view, 64> kPythonKeywords{{
    "and", "as", "assert", "async", "await", "break", "class", "continue",
    "def", "del", "elif", "else", "except", "finally", "for", "from", "global",
    "if", "import", "in", "is", "lambda", "match", "nonlocal", "not", "or",
    "pass", "raise", "return", "try", "while", "with", "yield", "None", "True",
    "False",
}};

constexpr std::array<std::string_view, 64> kShellKeywords{{
    "if", "then", "else", "elif", "fi", "for", "while", "until", "do", "done",
    "case", "esac", "function", "in", "select", "time", "coproc", "return",
    "exit", "local", "export", "readonly", "declare", "typeset", "unset",
    "shift", "source", "alias", "set", "trap", "eval", "exec", "sudo",
}};

constexpr std::array<std::string_view, 64> kRustKeywords{{
    "as", "async", "await", "break", "const", "continue", "crate", "dyn",
    "else", "enum", "extern", "false", "fn", "for", "if", "impl", "in", "let",
    "loop", "match", "mod", "move", "mut", "pub", "ref", "return", "self",
    "Self", "static", "struct", "super", "trait", "true", "type", "unsafe",
    "use", "where", "while", "union", "macro_rules", "yield", "box", "try",
    "abstract", "become", "final", "override", "priv", "typeof",
}};

constexpr std::array<std::string_view, 64> kJsKeywords{{
    "async", "await", "break", "case", "catch", "class", "const", "continue",
    "debugger", "default", "delete", "do", "else", "export", "extends", "false",
    "finally", "for", "function", "if", "import", "in", "instanceof", "let",
    "new", "null", "of", "return", "static", "super", "switch", "this", "throw",
    "true", "try", "typeof", "undefined", "var", "void", "while", "with",
    "yield", "interface", "type", "enum", "implements", "private", "public",
    "readonly", "namespace", "declare", "abstract", "as", "satisfies",
}};

constexpr std::array<std::string_view, 64> kTomlKeywords{{
    "true", "false", "inf", "nan", "local", "datetime", "date", "time",
}};

constexpr std::array<std::string_view, 64> kCMakeKeywords{{
    "if", "else", "elseif", "endif", "foreach", "endforeach", "function",
    "endfunction", "macro", "endmacro", "while", "endwhile", "break",
    "continue", "return", "set", "unset", "option", "project", "add_library",
    "add_executable", "target_link_libraries", "target_include_directories",
    "target_compile_options", "find_package", "include", "message", "install",
    "configure_file", "list", "string", "file", "math",
}};

constexpr std::array<std::string_view, 64> kJsConstants{{
    "true", "false", "null", "undefined", "NaN", "Infinity", "this",
}};

bool is_ident_start(unsigned char c) {
    return std::isalpha(c) != 0 || c == '_' || c >= 0x80U;
}

bool is_ident_char(unsigned char c) {
    return std::isalnum(c) != 0 || c == '_' || c >= 0x80U;
}

void push(TokenList& out, std::string_view text, SyntaxClass cls) {
    if (text.empty()) {
        return;
    }
    if (!out.empty() && out.back().cls == cls) {
        out.back().text.append(text);
        return;
    }
    out.push_back(StyledToken{std::string(text), cls});
}

bool language_is(std::string_view lang, std::string_view name) { return lang == name; }

bool line_comment_language(std::string_view lang) {
    return language_is(lang, "c") || language_is(lang, "cpp") ||
           language_is(lang, "rust") || language_is(lang, "js") ||
           language_is(lang, "ts");
}

bool hash_comment_language(std::string_view lang) {
    return language_is(lang, "python") || language_is(lang, "bash") ||
           language_is(lang, "toml") || language_is(lang, "cmake") ||
           language_is(lang, "fish");
}

bool keyword_for(std::string_view lang, std::string_view word) {
    if (language_is(lang, "c") || language_is(lang, "cpp")) {
        return contains_word(kCppKeywords, word);
    }
    if (language_is(lang, "python")) {
        return contains_word(kPythonKeywords, word);
    }
    if (language_is(lang, "bash") || language_is(lang, "fish")) {
        return contains_word(kShellKeywords, word);
    }
    if (language_is(lang, "rust")) {
        return contains_word(kRustKeywords, word);
    }
    if (language_is(lang, "js") || language_is(lang, "ts")) {
        return contains_word(kJsKeywords, word);
    }
    if (language_is(lang, "toml")) {
        return contains_word(kTomlKeywords, word);
    }
    if (language_is(lang, "cmake")) {
        return contains_word(kCMakeKeywords, word);
    }
    return false;
}

SyntaxClass identifier_class(
    std::string_view lang,
    std::string_view word,
    std::string_view rest) {
    if (language_is(lang, "json") &&
        (word == "true" || word == "false" || word == "null")) {
        return SyntaxClass::constant;
    }
    if (keyword_for(lang, word)) {
        if (language_is(lang, "js") || language_is(lang, "ts")) {
            if (contains_word(kJsConstants, word)) {
                return SyntaxClass::constant;
            }
        }
        if (word == "true" || word == "false" || word == "nullptr" ||
            word == "None" || word == "True" || word == "False") {
            return SyntaxClass::constant;
        }
        if (word == "int" || word == "char" || word == "float" ||
            word == "double" || word == "bool" || word == "void" ||
            word == "long" || word == "short" || word == "unsigned" ||
            word == "signed" || word == "auto" || word == "string" ||
            word == "str" || word == "Self") {
            return SyntaxClass::type;
        }
        return SyntaxClass::keyword;
    }
    if (language_is(lang, "json")) {
        return SyntaxClass::text;
    }
    std::size_t probe = 0;
    while (probe < rest.size() &&
           std::isspace(static_cast<unsigned char>(rest[probe])) != 0) {
        ++probe;
    }
    if (probe < rest.size() && rest[probe] == '(') {
        return SyntaxClass::function;
    }
    if ((language_is(lang, "python") && !word.empty() &&
         std::isupper(static_cast<unsigned char>(word.front())) != 0) ||
        (language_is(lang, "rust") && !word.empty() &&
         std::isupper(static_cast<unsigned char>(word.front())) != 0)) {
        return SyntaxClass::type;
    }
    return SyntaxClass::text;
}

bool scan_string(std::string_view line, std::size_t& pos, char quote) {
    std::size_t i = pos + 1;
    bool escaped = false;
    while (i < line.size()) {
        const char c = line[i];
        if (escaped) {
            escaped = false;
        } else if (c == '\\') {
            escaped = true;
        } else if (c == quote) {
            ++i;
            pos = i;
            return true;
        }
        ++i;
    }
    pos = i;
    return false;
}

HighlightedLine highlight_diff(std::string_view line) {
    HighlightedLine out;
    if (line.empty()) {
        return out;
    }
    if (line.rfind("+++", 0) == 0 || line.rfind("---", 0) == 0) {
        push(out, line, SyntaxClass::meta);
    } else if (line.front() == '+') {
        push(out, line, SyntaxClass::added);
    } else if (line.front() == '-') {
        push(out, line, SyntaxClass::removed);
    } else if (line.front() == '@') {
        push(out, line, SyntaxClass::meta);
    } else {
        push(out, line, SyntaxClass::text);
    }
    return out;
}

void highlight_code(std::string_view line, std::string_view lang, HighlightedLine& out) {
    std::size_t i = 0;
    while (i < line.size()) {
        const char c = line[i];
        const auto uc = static_cast<unsigned char>(c);

        if (line_comment_language(lang) && c == '/' && i + 1 < line.size() &&
            line[i + 1] == '/') {
            push(out, line.substr(i), SyntaxClass::comment);
            return;
        }
        if (line_comment_language(lang) && c == '/' && i + 1 < line.size() &&
            line[i + 1] == '*') {
            const std::size_t end = line.find("*/", i + 2);
            const std::size_t len = (end == std::string_view::npos) ? line.size() - i
                                                                    : end + 2 - i;
            push(out, line.substr(i, len), SyntaxClass::comment);
            i += len;
            continue;
        }
        if (hash_comment_language(lang) && c == '#') {
            if ((language_is(lang, "c") || language_is(lang, "cpp")) && i == 0) {
                push(out, line.substr(i), SyntaxClass::preprocessor);
            } else {
                push(out, line.substr(i), SyntaxClass::comment);
            }
            return;
        }
        if ((language_is(lang, "c") || language_is(lang, "cpp")) && c == '#' &&
            line.find_first_not_of(" \t") == i) {
            push(out, line.substr(i), SyntaxClass::preprocessor);
            return;
        }
        if (c == '"' || c == '\'' || (c == '`' && (language_is(lang, "js") ||
                                                    language_is(lang, "ts")))) {
            const std::size_t start = i;
            scan_string(line, i, c);
            const std::string_view token = line.substr(start, i - start);
            bool property = false;
            if (language_is(lang, "json") || language_is(lang, "toml")) {
                std::size_t probe = i;
                while (probe < line.size() &&
                       std::isspace(static_cast<unsigned char>(line[probe])) != 0) {
                    ++probe;
                }
                property = probe < line.size() && line[probe] == ':';
            }
            push(out, token, property ? SyntaxClass::property : SyntaxClass::string);
            continue;
        }
        if (std::isdigit(uc) != 0) {
            const std::size_t start = i;
            ++i;
            while (i < line.size()) {
                const char n = line[i];
                if (std::isalnum(static_cast<unsigned char>(n)) != 0 || n == '.' ||
                    n == '_' || n == '+' || n == '-') {
                    ++i;
                } else {
                    break;
                }
            }
            push(out, line.substr(start, i - start), SyntaxClass::number);
            continue;
        }
        if (is_ident_start(uc)) {
            const std::size_t start = i;
            ++i;
            while (i < line.size() &&
                   is_ident_char(static_cast<unsigned char>(line[i]))) {
                ++i;
            }
            const std::string_view word = line.substr(start, i - start);
            push(out, word, identifier_class(lang, word, line.substr(i)));
            continue;
        }
        if (language_is(lang, "cmake") && c == '$' && i + 1 < line.size() &&
            line[i + 1] == '{') {
            const std::size_t end = line.find('}', i + 2);
            const std::size_t len = (end == std::string_view::npos) ? line.size() - i
                                                                    : end + 1 - i;
            push(out, line.substr(i, len), SyntaxClass::property);
            i += len;
            continue;
        }
        if (std::strchr("+-*/%=<>!&|^~?:", c) != nullptr) {
            const std::size_t start = i;
            ++i;
            while (i < line.size() &&
                   std::strchr("+-*/%=<>!&|^~?:", line[i]) != nullptr) {
                ++i;
            }
            push(out, line.substr(start, i - start), SyntaxClass::operator_);
            continue;
        }
        if (std::isspace(uc) != 0) {
            const std::size_t start = i;
            ++i;
            while (i < line.size() &&
                   std::isspace(static_cast<unsigned char>(line[i])) != 0) {
                ++i;
            }
            push(out, line.substr(start, i - start), SyntaxClass::text);
            continue;
        }
        push(out, line.substr(i, 1), SyntaxClass::text);
        ++i;
    }
}

}  // namespace

std::string normalize_language(std::string_view info) {
    // Fence info strings may be plain (`python`), carry extra attributes
    // (`cpp title=foo`), or use Pandoc-style attributes (`{.python}`).
    std::size_t pos = 0;
    while (pos < info.size() &&
           std::isspace(static_cast<unsigned char>(info[pos])) != 0) {
        ++pos;
    }
    if (pos < info.size() && info[pos] == '{') {
        ++pos;
        while (pos < info.size() &&
               (info[pos] == '.' ||
                std::isspace(static_cast<unsigned char>(info[pos])) != 0)) {
            ++pos;
        }
    }
    std::string lang;
    while (pos < info.size()) {
        const char c = info[pos++];
        if (std::isspace(static_cast<unsigned char>(c)) != 0 || c == '}') {
            break;
        }
        lang.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(c))));
    }
    if (lang == "c" || lang == "h") return "c";
    if (lang == "cpp" || lang == "c++" || lang == "cc" || lang == "cxx" ||
        lang == "hpp" || lang == "hxx") return "cpp";
    if (lang == "python" || lang == "py") return "python";
    if (lang == "bash" || lang == "sh" || lang == "shell" || lang == "zsh") return "bash";
    if (lang == "fish") return "fish";
    if (lang == "rust" || lang == "rs") return "rust";
    if (lang == "js" || lang == "javascript" || lang == "mjs" || lang == "cjs") return "js";
    if (lang == "ts" || lang == "typescript" || lang == "tsx" || lang == "jsx") return "ts";
    if (lang == "json" || lang == "jsonc") return "json";
    if (lang == "toml") return "toml";
    if (lang == "cmake" || lang == "cmakelists.txt") return "cmake";
    if (lang == "diff" || lang == "patch" || lang == "udiff") return "diff";
    return {};
}

HighlightedLine highlight_syntax_line(std::string_view line, std::string_view language) {
    HighlightedLine out;
    if (line.empty()) {
        return out;
    }
    const std::string lang = normalize_language(language);
    if (lang.empty()) {
        push(out, line, SyntaxClass::text);
        return out;
    }
    if (lang == "diff") {
        return highlight_diff(line);
    }
    highlight_code(line, lang, out);
    if (out.empty()) {
        push(out, line, SyntaxClass::text);
    }
    return out;
}

std::string highlighted_plain_text(const HighlightedLine& line) {
    std::string out;
    for (const auto& tok : line) {
        out.append(tok.text);
    }
    return out;
}

config::Rgb syntax_color(SyntaxClass cls, const config::UiPalette& palette) {
    switch (cls) {
        case SyntaxClass::keyword:
            return palette.plan;
        case SyntaxClass::type:
            return palette.auto_mode;
        case SyntaxClass::function:
            return palette.build;
        case SyntaxClass::string:
            return palette.emerald;
        case SyntaxClass::property:
            return palette.auto_mode;
        case SyntaxClass::number:
            return palette.amber;
        case SyntaxClass::constant:
            return palette.amber;
        case SyntaxClass::comment:
            return config::Rgb{92, 92, 92};
        case SyntaxClass::preprocessor:
            return palette.coral;
        case SyntaxClass::operator_:
            return palette.muted;
        case SyntaxClass::added:
            return palette.diff_add_fg;
        case SyntaxClass::removed:
            return palette.diff_del_fg;
        case SyntaxClass::meta:
            return palette.auto_mode;
        case SyntaxClass::text:
        default:
            return palette.prose;
    }
}

}  // namespace agy::render
