#pragma once
// Brokered clipboard between page clients and the desktop (QClipboard).
//
// A wl_data_device_manager (v1) that replaces the inert endpoint:
//  * Copy (page → desktop): wl_data_device.set_selection from the admitted
//    client that has the seat keyboard is read (allow-listed MIME types only:
//    UTF-8 text, HTML, PNG; bounded size and time, non-blocking pipes) and
//    published to the desktop clipboard. A selection of any other client is
//    kept (and cancelled when replaced) but never read: a background page
//    cannot write the desktop clipboard.
//  * Paste (desktop → page): only the client that has the keyboard gets a
//    wl_data_offer of the desktop clipboard (the same allow-list); offers of
//    a client that lost the keyboard are dead (receive closes the fd), so a
//    page cannot read the clipboard in the background.
//  * Drag and drop inside one page client: start_drag is accepted only when
//    `dragAllowed` says the client is the focused page's and a button is held
//    on its own surface; the page then drives enter/motion/leave/drop on that
//    client's own surfaces (never another client's) and receive goes straight
//    to the source. Every other drag is cancelled at once.
//  * Desktop -> page drop (files, text): the page window forwards Qt's drag
//    events; the client under the pointer is offered the dragged types
//    (allow-list: text/uri-list, UTF-8 text, HTML, PNG) but can read them
//    only after the user dropped on it, never while the drag merely passes.
//  * Page -> desktop drag: when the in-page drag leaves the page, its
//    allow-listed data (UTF-8 text, HTML, PNG, file/http(s) URIs) is read
//    from the source (bounded) and handed to the page window, which runs the
//    desktop drag (QDrag) and reports whether it was dropped.
// Per client: at most 16 sources and 8 devices (more is fatal, as before).
#include <QByteArray>
#include <QHash>
#include <QImage>
#include <QObject>
#include <QString>
#include <QStringList>
#include <functional>
#include <memory>
#include <vector>

class QClipboard;
class QMimeData;
struct wl_client;
struct wl_display;
struct wl_global;
struct wl_resource;

namespace dalinira::engine::wayland {

class ClipboardBroker : public QObject {
  Q_OBJECT
 public:
  struct Limits {
    qint64 maxBytes = 16 * 1024 * 1024;  // per MIME type, each direction
    int transferTimeoutMs = 3000;
    int maxMimeTypes = 32;  // per source
  };
  // `admitted` is the compositor's admission rule; `host` the desktop
  // clipboard (QGuiApplication::clipboard() in the product).
  ClipboardBroker(wl_display *display, std::function<bool(wl_client *)> admitted, QClipboard *host,
                  Limits limits, QObject *parent = nullptr);
  ~ClipboardBroker() override;

  const wl_global *global() const { return global_; }
  // The client that has the seat keyboard now (nullptr: nobody).
  void setFocusClient(wl_client *client);
  // Before the client's resources go (its destroy signal): a later client
  // at the same address is never "focused" by mistake.
  void clientDestroyed(wl_client *client) {
    if (focus_ == client) focus_ = nullptr;
    if (drag_.client == client) drag_ = DragState();
  }

  // Set by the compositor: may `client` start a drag from `origin` now?
  void setDragPolicy(std::function<bool(wl_client *, wl_resource *origin)> allowed) { dragAllowed_ = std::move(allowed); }
  // The client of the drag in progress (nullptr: none).
  wl_client *dragClient() const { return drag_.active ? drag_.client : nullptr; }
  // Driven by the page window: the surface under the pointer (that drag
  // client's, or nullptr), surface-local position, time in ms.
  void dragMotion(wl_resource *surface, double x, double y, quint32 time);
  // Button released: drop on the current target if it accepted a type,
  // else the drag is cancelled.
  void dragDrop();
  void dragCancel();

  // Desktop -> page drag, driven by the page window from Qt's drag events.
  // `mime` is snapshotted at enter. `surface` nullptr: over no surface.
  void desktopDragEnter(wl_resource *surface, double x, double y, const QMimeData *mime);
  void desktopDragMotion(wl_resource *surface, double x, double y, quint32 time);
  void desktopDragLeave();
  // true: the target accepted a type and got the drop (its offer may now
  // receive); false: nothing was dropped.
  bool desktopDragDrop();
  bool desktopDragAccepted() const { return desktop_.active && !desktop_.accepted.isEmpty(); }

  // The in-page drag left the page: its data is read and `ready` gets it
  // (owned by the caller; nullptr: nothing allow-listed). The drag stays
  // in progress until finishDesktopExport(). false: no drag to export.
  bool dragExport(std::function<void(QMimeData *)> ready);
  bool dragExporting() const { return drag_.active && drag_.exporting; }
  // The desktop drag ended: dropped somewhere (the source is done) or not
  // (the source is cancelled).
  void finishDesktopExport(bool dropped);

  struct Counters {
    int published = 0, refusedUnfocused = 0, offersSent = 0, pastesServed = 0, receivesRefused = 0,
        transfersAborted = 0, dragsStarted = 0, dragsRefused = 0, drops = 0, dragTransfers = 0, desktopDrops = 0,
        desktopDropsServed = 0, desktopReceivesBeforeDrop = 0, exports = 0, exportsDropped = 0;
    qint64 bytesRead = 0, bytesWritten = 0;
  };
  const Counters &counters() const { return counters_; }

  // The allow-listed MIME types, in preference order (for tests and docs).
  static const QStringList &textMimeTypes();

  struct Source;
  struct Device;
  struct Offer;
  struct Reader;
  struct Writer;

  // libwayland callbacks (internal).
  void sourceCreated(wl_client *client, wl_resource *manager, uint32_t id);
  void deviceCreated(wl_client *client, wl_resource *manager, uint32_t id);
  void setSelection(wl_client *client, wl_resource *device, wl_resource *source);
  void startDrag(wl_client *client, wl_resource *source, wl_resource *origin);
  void dragAccepted(Offer *offer, const char *mime);
  void sourceDestroyed(Source *source);
  void deviceDestroyed(Device *device);
  void offerDestroyed(Offer *offer);
  void receive(Offer *offer, const char *mime, int fd);

 private:
  void publish(Source *source);
  void finishRead();
  void offerTo(wl_client *client);
  void killOffers(wl_client *client);
  void hostChanged();
  void cancelSelection();
  QByteArray bytesFor(const QString &mime) const;

  wl_display *display_;
  wl_global *global_ = nullptr;
  std::function<bool(wl_client *)> admitted_;
  QClipboard *host_;
  Limits limits_;
  wl_client *focus_ = nullptr;
  std::vector<Device *> devices_;
  std::vector<Offer *> offers_;
  Source *selection_ = nullptr;        // the current selection source (any client)
  std::vector<std::unique_ptr<Reader>> readers_;
  std::vector<std::unique_ptr<Writer>> writers_;
  // What the desktop clipboard holds, as offered to pages.
  QString hostText_, hostHtml_;
  QImage hostImage_;
  bool publishing_ = false;  // our own QClipboard write: not a desktop change
  struct DragState {
    bool active = false;
    wl_client *client = nullptr;
    Source *source = nullptr;
    wl_resource *target = nullptr;  // surface with enter sent
    QString accepted;
    bool exporting = false;  // left the page: desktop drag
  } drag_;
  // Where the current source read goes (clipboard publish or drag export).
  std::function<void(QMimeData *)> readDone_;
  Source *readSource_ = nullptr;
  void readSource(Source *source, bool withUris, std::function<void(QMimeData *)> done);
  void publishToHost(QMimeData *mime);
  std::function<bool(wl_client *, wl_resource *)> dragAllowed_;
  void dragLeave();
  void endDrag(bool cancelSource);
  struct DesktopDrag {
    bool active = false;
    wl_client *client = nullptr;
    wl_resource *target = nullptr;
    QStringList mimes;
    QHash<QString, QByteArray> data;
    QString accepted;
  } desktop_;
  // Data of the last desktop drop, served to its offers after the drop.
  QHash<QString, QByteArray> droppedData_;
  void desktopEnterSurface(wl_resource *surface, double x, double y);
  void desktopLeaveSurface();
  void startWriter(int fd, QByteArray data, int *completedCounter);
  Counters counters_;
};

}  // namespace dalinira::engine::wayland
