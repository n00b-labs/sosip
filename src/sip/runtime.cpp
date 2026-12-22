#include "sip/runtime.h"

#include <re.h>
#include "baresip.h"

namespace sosip {

bool BaresipRuntime::fail(const char *step, int err) {
    error_ = std::string(step) + " failed: " + std::to_string(err);
    return false;
}

bool BaresipRuntime::open(const Options &options) {
    error_.clear();
    if (int err = libre_init(); err)
        return fail("libre_init", err);
    libre_ = true;
    re_thread_async_init(4);
    async_ = true;

    if (int err = conf_configure_buf(reinterpret_cast<const uint8_t *>(options.config.data()),
                                     options.config.size());
        err)
        return fail("conf_configure_buf", err);
    conf_ = true;

    if (int err = baresip_init(conf_config()); err)
        return fail("baresip_init", err);
    baresip_ = true;

    if (options.add_loopback) {
        struct sa sa;
        const int err = sa_set_str(&sa, "127.0.0.1", 0);
        if (err || !baresip_network() || net_add_address(baresip_network(), &sa)) {
            error_ = "net_add_address(127.0.0.1) failed";
            return false;
        }
    }

    if (options.with_ua) {
        if (int err = ua_init("sosip", options.udp, options.tcp, false); err)
            return fail("ua_init (SIP stack)", err);
        ua_ = true;
    }

    if (int err = conf_modules(); err)
        return fail("conf_modules", err);
    return true;
}

void BaresipRuntime::close() {
    if (!libre_)
        return;
    if (ua_)
        ua_close();
    module_app_unload();
    if (conf_)
        conf_close();
    if (baresip_)
        baresip_close();
    mod_close();
    if (async_)
        re_thread_async_close();
    libre_close();
    libre_ = async_ = conf_ = baresip_ = ua_ = false;
}

} // namespace sosip
