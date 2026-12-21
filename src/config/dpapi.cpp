#include "config/dpapi.h"

#include "config/base64.h"

#include <windows.h>
#include <wincrypt.h>

namespace sosip {
namespace {
std::string last_error() {
    const DWORD e = GetLastError();
    return "DPAPI operation failed (error " + std::to_string(e) + ")";
}
} // namespace

bool dpapi_protect(const std::string &plaintext, std::vector<uint8_t> &out,
                   std::string &error) {
    DATA_BLOB in{};
    in.pbData = const_cast<unsigned char *>(reinterpret_cast<const unsigned char *>(plaintext.data()));
    in.cbData = static_cast<DWORD>(plaintext.size());
    DATA_BLOB blob{};
    if (!CryptProtectData(&in, nullptr, nullptr, nullptr, nullptr,
                          CRYPTPROTECT_UI_FORBIDDEN, &blob)) {
        error = last_error();
        return false;
    }
    out.assign(blob.pbData, blob.pbData + blob.cbData);
    LocalFree(blob.pbData);
    return true;
}

bool dpapi_unprotect(const std::vector<uint8_t> &blob_in, std::string &out,
                     std::string &error) {
    DATA_BLOB in{};
    in.pbData = const_cast<unsigned char *>(blob_in.data());
    in.cbData = static_cast<DWORD>(blob_in.size());
    DATA_BLOB out_blob{};
    if (!CryptUnprotectData(&in, nullptr, nullptr, nullptr, nullptr,
                            CRYPTPROTECT_UI_FORBIDDEN, &out_blob)) {
        error = last_error();
        return false;
    }
    out.assign(reinterpret_cast<const char *>(out_blob.pbData), out_blob.cbData);
    LocalFree(out_blob.pbData);
    return true;
}

bool dpapi_protect_base64(const std::string &plaintext, std::string &out_b64,
                          std::string &error) {
    std::vector<uint8_t> blob;
    if (!dpapi_protect(plaintext, blob, error))
        return false;
    out_b64 = base64_encode(blob);
    return true;
}

bool dpapi_unprotect_base64(const std::string &b64, std::string &out,
                            std::string &error) {
    std::vector<uint8_t> blob;
    if (!base64_decode(b64, blob)) {
        error = "stored password is not valid base64";
        return false;
    }
    return dpapi_unprotect(blob, out, error);
}

} // namespace sosip
