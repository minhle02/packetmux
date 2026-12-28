#include "packetmux/sdk/Errors.h"

namespace packetmux::sdk {

const char* ReasonError::nameOf(const ReasonCode i_code) {
  switch (i_code) {
    case REASON_CODE_OK:
      return "OK";
    case REASON_CODE_PEER_CLOSED:
      return "PEER_CLOSED";
    case REASON_CODE_CONNECT_FAILED:
      return "CONNECT_FAILED";
    case REASON_CODE_POLICY_DENIED:
      return "POLICY_DENIED";
    case REASON_CODE_LIMIT_EXCEEDED:
      return "LIMIT_EXCEEDED";
    case REASON_CODE_TRANSPORT_LOST:
      return "TRANSPORT_LOST";
    case REASON_CODE_KILLED:
      return "KILLED";
    case REASON_CODE_AUTH_REVOKED:
      return "AUTH_REVOKED";
    case REASON_CODE_TIMEOUT:
      return "TIMEOUT";
    case REASON_CODE_PROTOCOL_ERROR:
      return "PROTOCOL_ERROR";
    case REASON_CODE_UNSUPPORTED_KIND:
      return "UNSUPPORTED_KIND";
    case REASON_CODE_SESSION_NOT_FOUND:
      return "SESSION_NOT_FOUND";
    case REASON_CODE_MAX:
      break;
  }
  return "UNKNOWN";
}

}  // namespace packetmux::sdk
