#pragma once

#include <string>

namespace sosip {

// One baresip/re lifetime on the calling thread, opened in the order of
// baresip's own main.c: libre_init, re_thread_async_init,
// conf_configure_buf, baresip_init, [127.0.0.1 as a local address],
// [ua_init], conf_modules. close() undoes every step that succeeded, in
// reverse (ua_close, module_app_unload, conf_close, baresip_close,
// mod_close, re_thread_async_close, libre_close).
//
// Callers stop their own calls, registrations, timers and bevent
// handlers before close(); the destructor closes too.
class BaresipRuntime {
public:
    struct Options {
        std::string config;     // in-memory config, as conf_configure_buf takes it
        bool add_loopback = true; // add 127.0.0.1 (baresip skips loopback itself)
        bool with_ua = true;      // run ua_init (else no SIP stack, e.g. --list-devices)
        bool udp = true;          // ua_init transports; a "sip_transports" line
        bool tcp = false;         // in the config overrides both
    };

    BaresipRuntime() = default;
    ~BaresipRuntime() { close(); }
    BaresipRuntime(const BaresipRuntime &) = delete;
    BaresipRuntime &operator=(const BaresipRuntime &) = delete;

    // False when a step failed; error() names it with its error code.
    bool open(const Options &options);
    void close();

    bool ua_ready() const { return ua_; }
    const std::string &error() const { return error_; }

private:
    bool fail(const char *step, int err);

    bool libre_ = false;
    bool async_ = false;
    bool conf_ = false;
    bool baresip_ = false;
    bool ua_ = false;
    std::string error_;
};

} // namespace sosip
