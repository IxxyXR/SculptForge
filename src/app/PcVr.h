// SculptForge - open source digital sculpting
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <memory>

namespace sf {
class App;
struct AppOptions;

// Lives inside App::run, while the main window's WGL context is current.
class PcVr {
public:
    static bool requested(const AppOptions& options);
    explicit PcVr(const AppOptions& options);
    ~PcVr();
    bool enabled() const { return bool(state_); }
    bool rendering() const;
    void begin(App& app, int width, int height);
    void drawCursor() const;
    void submit(App& app, int width, int height);
    void skip(App& app);

private:
    struct State;
    std::unique_ptr<State> state_;
    void pointer(App& app, int width, int height);
    void release(App& app);
};
} // namespace sf
