#pragma once
#include "base.hpp"

namespace sg {
// Android elapsedRealtime includes sleep. Keep the origin, DEX implementation
// and fast JNI call on exactly the same millisecond time base.
u64 elapsedRealtimeMs();
bool verifyRsaSha256(string_view x509,string_view message,string_view signature);
string gcmOpen(string_view key,string_view nonce,string_view input,string_view aad);
}
