#pragma once

#include <string>
#include <vector>
#include <cstdint>

namespace sosip {

// Windows DPAPI, user scope, CRYPTPROTECT_UI_FORBIDDEN. The password is
// held in memory only; only the protected blob is ever written to disk.
bool dpapi_protect(const std::string &plaintext, std::vector<uint8_t> &out,
                   std::string &error);
bool dpapi_unprotect(const std::vector<uint8_t> &blob, std::string &out,
                     std::string &error);
// Convenience: protect to a base64 string / unprotect from base64.
bool dpapi_protect_base64(const std::string &plaintext, std::string &out_b64,
                          std::string &error);
bool dpapi_unprotect_base64(const std::string &b64, std::string &out,
                            std::string &error);

} // namespace sosip
