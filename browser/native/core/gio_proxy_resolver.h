#pragma once

// GIO network paths in DaliNira's process under DaliNira's proxy decision
// (core/proxy_policy.h): a GProxyResolver that answers from ProxyPolicy::route()
// (no second reader of the system configuration), registered with the highest
// priority on GIO's "gio-proxy-resolver" extension point, so
// g_proxy_resolver_get_default() and every GSocketClient /
// GProxyAddressEnumerator use it instead of libproxy (which turns an unusable
// proxy into direct://).
//   DIRECT      "direct://"
//   PROXY/PAC   the route's first proxy (http://, https://, socks5://; SOCKS5
//               resolves names remotely), with its credentials
//   anything else: an error (G_IO_ERROR_PROXY_FAILED): no connection
//
// Call before anything asks GIO for its default resolver (GIO keeps the first
// one); main() does, before QApplication. Returns false when another default
// was already chosen. Separate processes (the Gecko host) are not covered:
// they get their proxy from DaliNira explicitly.

namespace dalinira::network {

bool installGioProxyResolver();

}  // namespace dalinira::network
