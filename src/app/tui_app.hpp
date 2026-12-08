#pragma once

#include <memory>

#include "repl.hpp"

namespace agy::app {

/// Full-screen OpenCode-style TUI coordinator. Reuses the ACP backend and
/// event loop primitives but renders with the cell-grid ScreenBuffer instead
/// of scrollback output.
class TuiApp {
public:
    explicit TuiApp(AppOptions opts);
    ~TuiApp();

    TuiApp(const TuiApp&) = delete;
    TuiApp& operator=(const TuiApp&) = delete;
    TuiApp(TuiApp&&) = delete;
    TuiApp& operator=(TuiApp&&) = delete;

    int run();

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace agy::app
