// GIO first: its headers use the identifier "signals", which Qt defines.
#if defined(DALINIRA_HAS_GIO)
#include <gio/gio.h>
#endif

#include "gio_proxy_resolver.h"

#include "proxy_policy.h"

#include <QUrl>

namespace dalinira::network {

#if defined(DALINIRA_HAS_GIO)
namespace {

constexpr const char *kExtensionName = "dalinira";

char **lookupUris(const gchar *uri, GError **error) {
  const QUrl target(QString::fromUtf8(uri));
  const ProxyRoute route = ProxyPolicy::instance().route(target);
  if (route.kind == ProxyRoute::Kind::Direct) {
    char **out = g_new0(char *, 2);
    out[0] = g_strdup("direct://");
    return out;
  }
  if (route.kind == ProxyRoute::Kind::Proxies && !route.proxies.isEmpty()) {
    // The first proxy only: GIO would try the next entries, and a PAC's
    // DIRECT is not among them (parsePacResult keeps proxies only).
    // GIO names SOCKS5 "socks5" (it sends the host name to the proxy: remote
    // DNS, as socks5h means elsewhere).
    QString uri = route.proxies.first().uri();
    if (uri.startsWith(QLatin1String("socks5h://"))) uri.replace(0, 7, QStringLiteral("socks5"));
    const QByteArray proxy = uri.toUtf8();
    char **out = g_new0(char *, 2);
    out[0] = g_strdup(proxy.constData());
    return out;
  }
  g_set_error(error, G_IO_ERROR, G_IO_ERROR_PROXY_FAILED, "Blocked by DaliNira's proxy policy: %s",
              route.reason.isEmpty() ? "no proxy route" : route.reason.toUtf8().constData());
  return nullptr;
}

struct DaliNiraProxyResolver {
  GObject parent;
};
struct DaliNiraProxyResolverClass {
  GObjectClass parent_class;
};

gboolean isSupported(GProxyResolver *) { return TRUE; }

gchar **lookup(GProxyResolver *, const gchar *uri, GCancellable *, GError **error) { return lookupUris(uri, error); }

void lookupAsync(GProxyResolver *resolver, const gchar *uri, GCancellable *cancellable, GAsyncReadyCallback callback,
                 gpointer userData) {
  GTask *task = g_task_new(resolver, cancellable, callback, userData);
  g_task_set_task_data(task, g_strdup(uri), g_free);
  g_task_run_in_thread(task, [](GTask *t, gpointer, gpointer data, GCancellable *) {
    GError *error = nullptr;
    char **uris = lookupUris(static_cast<const gchar *>(data), &error);
    if (uris) g_task_return_pointer(t, uris, reinterpret_cast<GDestroyNotify>(g_strfreev));
    else g_task_return_error(t, error);
  });
  g_object_unref(task);
}

gchar **lookupFinish(GProxyResolver *, GAsyncResult *result, GError **error) {
  return static_cast<gchar **>(g_task_propagate_pointer(G_TASK(result), error));
}

void resolverInterfaceInit(GProxyResolverInterface *iface) {
  iface->is_supported = isSupported;
  iface->lookup = lookup;
  iface->lookup_async = lookupAsync;
  iface->lookup_finish = lookupFinish;
}

GType resolverType() {
  static GType type = 0;
  if (g_once_init_enter(&type)) {
    const GTypeInfo info{sizeof(DaliNiraProxyResolverClass), nullptr, nullptr, nullptr, nullptr, nullptr,
                         sizeof(DaliNiraProxyResolver), 0, nullptr, nullptr};
    const GType t = g_type_register_static(G_TYPE_OBJECT, "DaliNiraProxyResolver", &info, GTypeFlags(0));
    const GInterfaceInfo iface{reinterpret_cast<GInterfaceInitFunc>(resolverInterfaceInit), nullptr, nullptr};
    g_type_add_interface_static(t, G_TYPE_PROXY_RESOLVER, &iface);
    g_once_init_leave(&type, t);
  }
  return type;
}

}  // namespace

bool installGioProxyResolver() {
  static bool installed = false;
  if (!installed) {
    // Makes GIO register its extension points without choosing a default yet.
    g_type_ensure(G_TYPE_PROXY_RESOLVER);
    if (!g_io_extension_point_lookup(G_PROXY_RESOLVER_EXTENSION_POINT_NAME)) {
      GIOExtensionPoint *ep = g_io_extension_point_register(G_PROXY_RESOLVER_EXTENSION_POINT_NAME);
      g_io_extension_point_set_required_type(ep, G_TYPE_PROXY_RESOLVER);
    }
    g_io_extension_point_implement(G_PROXY_RESOLVER_EXTENSION_POINT_NAME, resolverType(), kExtensionName, G_MAXINT);
    installed = true;
  }
  GProxyResolver *current = g_proxy_resolver_get_default();
  return current && G_TYPE_CHECK_INSTANCE_TYPE(current, resolverType());
}

#else

bool installGioProxyResolver() { return false; }

#endif

}  // namespace dalinira::network
