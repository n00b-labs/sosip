#pragma once

#include <string>

namespace sosip {

// Stable error codes for registration failures. Printed as
// "error: <Code>: <message>" and mapped from baresip bevent text,
// which carries either a numeric SIP status (e.g. "401 Unauthorized")
// or an errno-style string (e.g. "ETIMEDOUT") with no structured code.
enum class ErrorCode {
    Ok,
    AuthFailed,
    NotFound,
    Busy,
    ServerError,
    Timeout,
    NetworkUnreachable,
    InvalidAccount,
    Unknown,
};

struct MappedError {
    ErrorCode code = ErrorCode::Unknown;
    std::string message;
};

// Map bevent_get_text() output (SIP status text or errno string).
MappedError map_bevent_text(const char *text);
// Map an errno value (e.g. ETIMEDOUT, ECONNREFUSED).
MappedError map_errno(int errnum);
// Map a timeout expiry (no bevent arrived before --timeout-ms).
MappedError map_timeout(int timeout_ms);
// Map a synchronous ua_alloc/ua_register failure.
MappedError map_invalid_account(const std::string &detail);

const char *error_code_name(ErrorCode code);
bool parse_sip_status(const char *text, int &status_out);

} // namespace sosip
