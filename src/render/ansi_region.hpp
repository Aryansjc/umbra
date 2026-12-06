#pragma once

#include <cstddef>
#include <string>
#include <string_view>

namespace agy::render {

/// Injectable output destination so rendering is unit-testable without global stdout.
class IOutputSink {
public:
    IOutputSink() = default;
    virtual ~IOutputSink() = default;
    IOutputSink(const IOutputSink&) = delete;
    IOutputSink& operator=(const IOutputSink&) = delete;
    IOutputSink(IOutputSink&&) = delete;
    IOutputSink& operator=(IOutputSink&&) = delete;

    virtual void write(std::string_view bytes) = 0;
    virtual void flush() = 0;
};

/// Buffered POSIX fd output sink (default: STDOUT_FILENO).
class FdOutputSink final : public IOutputSink {
public:
    explicit FdOutputSink(int fd) noexcept;
    ~FdOutputSink() override;

    FdOutputSink(const FdOutputSink&) = delete;
    FdOutputSink& operator=(const FdOutputSink&) = delete;
    FdOutputSink(FdOutputSink&&) = delete;
    FdOutputSink& operator=(FdOutputSink&&) = delete;

    void write(std::string_view bytes) override;
    void flush() override;

private:
    int fd_{-1};
    std::string buffer_;
};

/// In-memory output sink for deterministic unit tests.
class StringOutputSink final : public IOutputSink {
public:
    void write(std::string_view bytes) override { output_.append(bytes); }
    void flush() override {}

    const std::string& str() const noexcept { return output_; }
    void clear() { output_.clear(); }

private:
    std::string output_;
};

/// Controls transient tail overwrites while keeping finalized blocks permanently in scrollback.
class AnsiRegion {
public:
    AnsiRegion(IOutputSink& sink, std::size_t term_cols, bool ansi_enabled) noexcept;

    void set_term_cols(std::size_t cols) noexcept;
    std::size_t term_cols() const noexcept { return term_cols_; }

    void set_ansi_enabled(bool enabled) noexcept;
    bool ansi_enabled() const noexcept { return ansi_enabled_; }

    void update_transient(std::string_view content);
    void clear_transient();
    void commit_block(std::string_view finalized_text);

    std::size_t active_rows() const noexcept { return active_rows_; }

private:
    IOutputSink* sink_;
    std::size_t term_cols_{80};
    bool ansi_enabled_{true};
    std::size_t active_rows_{0};
};

}  // namespace agy::render
