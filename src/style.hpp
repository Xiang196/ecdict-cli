#pragma once

struct Style {
    bool enabled = true;

    const char* reset() const { return enabled ? "\033[0m" : ""; }
    const char* bold() const { return enabled ? "\033[1m" : ""; }
    const char* dim() const { return enabled ? "\033[2m" : ""; }
    const char* italic() const { return enabled ? "\033[3m" : ""; }
    const char* cyan() const { return enabled ? "\033[36m" : ""; }
    const char* bold_cyan() const { return enabled ? "\033[1;36m" : ""; }
    const char* yellow() const { return enabled ? "\033[33m" : ""; }
    const char* green() const { return enabled ? "\033[32m" : ""; }
    const char* magenta() const { return enabled ? "\033[35m" : ""; }
    const char* blue() const { return enabled ? "\033[34m" : ""; }
    const char* red() const { return enabled ? "\033[31m" : ""; }
    const char* gray() const { return enabled ? "\033[90m" : ""; }
};
