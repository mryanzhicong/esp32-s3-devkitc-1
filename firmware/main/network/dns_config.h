#pragma once

// Runtime custom-DNS configuration. Persisted as one NVS record; without a
// saved record custom DNS is off and the router's DHCP servers are used.
namespace DnsConfig {
// Loads the saved record (or the compile-time defaults). Call after NVS init
// and before the network starts.
void load();

bool enabled();
const char *primary();
const char *secondary();

// Persists enabled + primary + secondary as one record. Returns false when the
// addresses are invalid or NVS cannot be written. Empty secondary is allowed.
bool save(bool enabled, const char *primary, const char *secondary);
}
