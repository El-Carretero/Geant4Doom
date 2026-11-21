// SPDX-License-Identifier: GPL-2.0-or-later
#include "relative-mouse.hh"

#include <X11/Xlib.h>
#include <X11/extensions/XInput2.h>

RelativeMouse::~RelativeMouse() { stop(); }

bool RelativeMouse::start()
{
    display_ = XOpenDisplay(nullptr);
    if (!display_) return false;

    int eventBase, errorBase;
    int major = 2, minor = 2;
    if (!XQueryExtension(display_, "XInputExtension", &opcode_, &eventBase, &errorBase) ||
        XIQueryVersion(display_, &major, &minor) != Success ||
        (major == 2 && minor < 2)) {
        stop();
        return false;
    }

    unsigned char bits[XIMaskLen(XI_RawMotion)] = {};
    XISetMask(bits, XI_RawMotion);
    XIEventMask mask{XIAllMasterDevices, sizeof(bits), bits};
    XISelectEvents(display_, DefaultRootWindow(display_), &mask, 1);
    XSync(display_, False);
    return true;
}

void RelativeMouse::stop()
{
    if (!display_) return;
    XCloseDisplay(display_);
    display_ = nullptr;
}

double RelativeMouse::takeHorizontal(bool rejectAbsolute)
{
    if (!display_) return 0;

    double dx = 0;
    double lastX = -1;
    double lastY = -1;
    while (XPending(display_)) {
        XEvent event;
        XNextEvent(display_, &event);
        auto& cookie = event.xcookie;
        if (event.type != GenericEvent || cookie.extension != opcode_ || cookie.evtype != XI_RawMotion ||
            !XGetEventData(display_, &cookie)) continue;

        const auto& motion = *static_cast<const XIRawEvent*>(cookie.data);
        const auto& axes = motion.valuators;
        if (axes.mask_len > 0) {
            const bool hasX = XIMaskIsSet(axes.mask, 0);
            const bool hasY = XIMaskIsSet(axes.mask, 1);
            lastX = hasX ? motion.raw_values[0] : -1;
            lastY = hasY ? motion.raw_values[hasX ? 1 : 0] : -1;
            if (hasX) dx += lastX;
        }
        XFreeEventData(display_, &cookie);
    }

    // The XTEST device also delivers absolute positions as raw valuators.
    // Reject coordinate packets when the client drops its pointer lock.
    // Query once for an ambiguous batch, never once per mouse event.
    if (rejectAbsolute && dx != 0 && lastX >= 0 && lastY >= 0) {
        const Window root = DefaultRootWindow(display_);
        Window actualRoot, child;
        int rootX, rootY, windowX, windowY;
        unsigned int buttons;
        if (XQueryPointer(display_, root, &actualRoot, &child,
                          &rootX, &rootY, &windowX, &windowY, &buttons) &&
            rootX == lastX && rootY == lastY) {
            return 0;
        }
    }
    return dx;
}
