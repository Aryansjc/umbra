#include "diff_formatter.hpp"

#include <algorithm>
#include <sstream>
#include <vector>

#include "utf8_width.hpp"

namespace agy::render {

namespace {

struct DiffOp {
    enum class Kind : std::uint8_t { equal, del, add };
    Kind kind{Kind::equal};
    std::size_t old_idx{0};
    std::size_t new_idx{0};
};

std::vector<std::string> split_lines(std::string_view text) {
    std::vector<std::string> lines;
    if (text.empty()) {
        return lines;
    }
    std::size_t start = 0;
    while (start < text.size()) {
        const std::size_t nl = text.find('\n', start);
        if (nl == std::string_view::npos) {
            std::string line(text.substr(start));
            if (!line.empty() && line.back() == '\r') {
                line.pop_back();
            }
            lines.push_back(std::move(line));
            break;
        }
        std::string line(text.substr(start, nl - start));
        if (!line.empty() && line.back() == '\r') {
            line.pop_back();
        }
        lines.push_back(std::move(line));
        start = nl + 1;
    }
    return lines;
}

std::vector<DiffOp> compute_lcs_diff(
    const std::vector<std::string>& a,
    const std::vector<std::string>& b) {
    const std::size_t n = a.size();
    const std::size_t m = b.size();
    std::vector<DiffOp> ops;

    if (n == 0) {
        ops.reserve(m);
        for (std::size_t j = 0; j < m; ++j) {
            ops.push_back({DiffOp::Kind::add, 0, j});
        }
        return ops;
    }
    if (m == 0) {
        ops.reserve(n);
        for (std::size_t i = 0; i < n; ++i) {
            ops.push_back({DiffOp::Kind::del, i, 0});
        }
        return ops;
    }

    // Trim common prefix & suffix first to keep DP tiny on real file edits
    std::size_t prefix = 0;
    while (prefix < n && prefix < m && a[prefix] == b[prefix]) {
        ++prefix;
    }
    std::size_t suffix = 0;
    while (suffix < (n - prefix) && suffix < (m - prefix) &&
           a[n - 1 - suffix] == b[m - 1 - suffix]) {
        ++suffix;
    }

    const std::size_t mid_n = n - prefix - suffix;
    const std::size_t mid_m = m - prefix - suffix;

    for (std::size_t i = 0; i < prefix; ++i) {
        ops.push_back({DiffOp::Kind::equal, i, i});
    }

    if (mid_n * mid_m <= 2000000ULL) {
        const std::size_t stride = mid_m + 1;
        std::vector<std::uint32_t> dp((mid_n + 1) * stride, 0);
        for (std::size_t i = mid_n; i-- > 0;) {
            for (std::size_t j = mid_m; j-- > 0;) {
                if (a[prefix + i] == b[prefix + j]) {
                    dp[i * stride + j] = dp[(i + 1) * stride + (j + 1)] + 1;
                } else {
                    dp[i * stride + j] = std::max(
                        dp[(i + 1) * stride + j],
                        dp[i * stride + (j + 1)]);
                }
            }
        }
        std::size_t i = 0;
        std::size_t j = 0;
        while (i < mid_n && j < mid_m) {
            if (a[prefix + i] == b[prefix + j]) {
                ops.push_back({DiffOp::Kind::equal, prefix + i, prefix + j});
                ++i;
                ++j;
            } else if (dp[(i + 1) * stride + j] >= dp[i * stride + (j + 1)]) {
                ops.push_back({DiffOp::Kind::del, prefix + i, prefix + j});
                ++i;
            } else {
                ops.push_back({DiffOp::Kind::add, prefix + i, prefix + j});
                ++j;
            }
        }
        while (i < mid_n) {
            ops.push_back({DiffOp::Kind::del, prefix + i, prefix + j});
            ++i;
        }
        while (j < mid_m) {
            ops.push_back({DiffOp::Kind::add, prefix + i, prefix + j});
            ++j;
        }
    } else {
        for (std::size_t i = 0; i < mid_n; ++i) {
            ops.push_back({DiffOp::Kind::del, prefix + i, prefix});
        }
        for (std::size_t j = 0; j < mid_m; ++j) {
            ops.push_back({DiffOp::Kind::add, prefix + mid_n, prefix + j});
        }
    }

    for (std::size_t k = 0; k < suffix; ++k) {
        ops.push_back({DiffOp::Kind::equal, n - suffix + k, m - suffix + k});
    }
    return ops;
}

std::string pad_num(std::size_t num, std::size_t width, bool show) {
    if (!show) {
        std::string spaces(width, ' ');
        return spaces;
    }
    std::string s = std::to_string(num);
    if (s.size() < width) {
        return std::string(width - s.size(), ' ') + s;
    }
    return s;
}

}  // namespace

std::string format_tool_diff(
    const core::ToolDiff& diff,
    const config::Theme& theme,
    const DiffRenderOptions& opts,
    DiffStats* stats_out) {
    const std::vector<std::string> old_lines =
        diff.has_old_text ? split_lines(diff.old_text) : std::vector<std::string>{};
    const std::vector<std::string> new_lines = split_lines(diff.new_text);

    const std::vector<DiffOp> ops = compute_lcs_diff(old_lines, new_lines);
    if (stats_out != nullptr) {
        stats_out->added = 0;
        stats_out->removed = 0;
        for (const auto& op : ops) {
            if (op.kind == DiffOp::Kind::add) {
                ++stats_out->added;
            } else if (op.kind == DiffOp::Kind::del) {
                ++stats_out->removed;
            }
        }
    }
    if (ops.empty()) {
        return {};
    }

    // Build hunks with context_lines before & after edits
    struct HunkRange {
        std::size_t start{0};
        std::size_t end{0};  // exclusive
    };
    std::vector<HunkRange> hunks;
    for (std::size_t i = 0; i < ops.size(); ++i) {
        if (ops[i].kind == DiffOp::Kind::equal) {
            continue;
        }
        const std::size_t s = (i > opts.context_lines) ? (i - opts.context_lines) : 0;
        const std::size_t e = std::min(ops.size(), i + opts.context_lines + 1);
        if (!hunks.empty() && s <= hunks.back().end) {
            hunks.back().end = std::max(hunks.back().end, e);
        } else {
            hunks.push_back({s, e});
        }
    }
    if (hunks.empty()) {
        return {};
    }

    const std::size_t max_line_no =
        std::max({std::size_t{1}, old_lines.size(), new_lines.size()});
    const std::size_t num_w = std::max<std::size_t>(2, std::to_string(max_line_no).size());

    std::vector<std::string> rendered;
    for (const auto& h : hunks) {
        std::size_t old_start = 0;
        std::size_t new_start = 0;
        std::size_t old_count = 0;
        std::size_t new_count = 0;
        bool has_old_start = false;
        bool has_new_start = false;

        for (std::size_t idx = h.start; idx < h.end; ++idx) {
            const auto& op = ops[idx];
            if (op.kind == DiffOp::Kind::equal || op.kind == DiffOp::Kind::del) {
                if (!has_old_start) {
                    old_start = op.old_idx + 1;
                    has_old_start = true;
                }
                ++old_count;
            }
            if (op.kind == DiffOp::Kind::equal || op.kind == DiffOp::Kind::add) {
                if (!has_new_start) {
                    new_start = op.new_idx + 1;
                    has_new_start = true;
                }
                ++new_count;
            }
        }
        if (!has_old_start) {
            old_start = ops[h.start].old_idx;
        }
        if (!has_new_start) {
            new_start = ops[h.start].new_idx;
        }

        std::ostringstream hdr;
        hdr << opts.gutter_prefix << theme.info << "@@ -" << old_start << ',' << old_count
            << " +" << new_start << ',' << new_count << " @@" << theme.reset;
        rendered.push_back(core::truncate_to_columns(hdr.str(), opts.term_cols));

        for (std::size_t idx = h.start; idx < h.end; ++idx) {
            const auto& op = ops[idx];
            std::ostringstream line_ss;
            line_ss << opts.gutter_prefix;
            if (op.kind == DiffOp::Kind::equal) {
                line_ss << theme.muted
                        << pad_num(op.old_idx + 1, num_w, true) << ' '
                        << pad_num(op.new_idx + 1, num_w, true) << " │ "
                        << theme.reset << theme.prose << ' ' << old_lines[op.old_idx]
                        << theme.reset;
            } else if (op.kind == DiffOp::Kind::del) {
                line_ss << theme.muted
                        << pad_num(op.old_idx + 1, num_w, true) << ' '
                        << pad_num(0, num_w, false) << " │ " << theme.reset
                        << theme.diff_del << '-' << old_lines[op.old_idx] << theme.reset;
            } else {
                line_ss << theme.muted
                        << pad_num(0, num_w, false) << ' '
                        << pad_num(op.new_idx + 1, num_w, true) << " │ " << theme.reset
                        << theme.diff_add << '+' << new_lines[op.new_idx] << theme.reset;
            }
            rendered.push_back(core::truncate_to_columns(line_ss.str(), opts.term_cols));
        }
    }

    std::ostringstream out;
    const std::size_t limit =
        (opts.max_lines > 0 && rendered.size() > opts.max_lines) ? opts.max_lines : rendered.size();
    for (std::size_t i = 0; i < limit; ++i) {
        out << rendered[i] << '\n';
    }
    if (rendered.size() > limit) {
        const std::size_t more = rendered.size() - limit;
        out << opts.gutter_prefix << theme.muted << "… +" << more << " more diff lines";
        if (opts.expand_step_id > 0) {
            out << " (/expand #" << opts.expand_step_id << ')';
        }
        out << theme.reset << '\n';
    }
    return out.str();
}

}  // namespace agy::render
