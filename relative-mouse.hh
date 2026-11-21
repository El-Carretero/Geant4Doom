// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

struct _XDisplay;

class RelativeMouse {
public:
    RelativeMouse() = default;
    ~RelativeMouse();
    RelativeMouse(const RelativeMouse&) = delete;
    RelativeMouse& operator=(const RelativeMouse&) = delete;

    bool start();
    void stop();
    bool active() const { return display_ != nullptr; }
    double takeHorizontal(bool rejectAbsolute);

private:
    _XDisplay* display_ = nullptr;
    int opcode_ = 0;
};
