// Stage 1 prototype test client: a plain Qt raster window run with
// QT_QPA_PLATFORM=wayland against the private compositor. No Gecko, no GTK.
//
// It shows four solid quadrants (red, green / blue, yellow) and, with
// --child, a magenta native child window (a wl_subsurface, like GTK's
// MozContainer surface), and records what it receives (configure size,
// scale, window states, keys, pointer) as JSON lines.
//
//   --title T          xdg_toplevel title
//   --out FILE         JSON lines output (appended, flushed per line)
//   --size WxH         initial size
//   --child X,Y,W,H    native child window (sub-surface)
//   --animate          paint continuously (update() after each frame)
//   --title-delay MS   map with another title, set --title MS later
//   --popup            after 300 ms, show a cyan tooltip-type window (xdg_popup)
//   --popup-at X,Y     the popup's position relative to the window (default 10,10)
//   --wait-stdin       read one line from stdin before connecting
//   --fork-child       fork; the child (a descendant) becomes the client

#include <QFile>
#include <QGuiApplication>
#include <QJsonDocument>
#include <QJsonObject>
#include <QKeyEvent>
#include <QMouseEvent>
#include <QPainter>
#include <QRasterWindow>
#include <QTimer>
#include <QWheelEvent>

#include <cstdio>
#include <cstring>
#include <string>
#include <sys/resource.h>
#include <sys/wait.h>
#include <unistd.h>
#include <vector>

namespace {

QFile *g_out = nullptr;

void record(QJsonObject o) {
  if (!g_out) return;
  o.insert(QStringLiteral("pid"), qint64(getpid()));
  g_out->write(QJsonDocument(o).toJson(QJsonDocument::Compact) + '\n');
  g_out->flush();
}

class Window : public QRasterWindow {
 public:
  Window(bool child, bool animate, bool popup = false) : child_(child), animate_(animate), popup_(popup) {}

 protected:
  void paintEvent(QPaintEvent *) override {
    QPainter p(this);
    const int w = width(), h = height();
    if (popup_) {
      p.fillRect(QRect(0, 0, w, h), QColor(0, 255, 255));
    } else if (child_) {
      p.fillRect(QRect(0, 0, w, h), QColor(255, 0, 255));
    } else {
      p.fillRect(QRect(0, 0, w / 2, h / 2), QColor(255, 0, 0));
      p.fillRect(QRect(w / 2, 0, w - w / 2, h / 2), QColor(0, 255, 0));
      p.fillRect(QRect(0, h / 2, w / 2, h - h / 2), QColor(0, 0, 255));
      p.fillRect(QRect(w / 2, h / 2, w - w / 2, h - h / 2), QColor(255, 255, 0));
    }
    ++paints_;
    record({{"ev", "paint"}, {"child", child_}, {"n", paints_}, {"w", w}, {"h", h}, {"dpr", devicePixelRatio()}});
    if (animate_ && !child_) update();  // next frame: Qt waits for the frame callback
  }
  void resizeEvent(QResizeEvent *) override {
    record({{"ev", "resize"}, {"child", child_}, {"w", width()}, {"h", height()}, {"dpr", devicePixelRatio()}});
  }
  void exposeEvent(QExposeEvent *e) override {
    record({{"ev", "expose"}, {"child", child_}, {"exposed", isExposed()}});
    QRasterWindow::exposeEvent(e);
  }
  bool event(QEvent *e) override {
    switch (e->type()) {
      case QEvent::Enter: record({{"ev", "enter"}, {"child", child_}}); break;
      case QEvent::Leave: record({{"ev", "leave"}, {"child", child_}}); break;
      case QEvent::Hide: record({{"ev", "hide"}, {"child", child_}, {"popup", popup_}}); break;
      case QEvent::Show: record({{"ev", "show"}, {"child", child_}, {"popup", popup_}}); break;
      case QEvent::FocusIn: record({{"ev", "focus"}, {"in", true}}); break;
      case QEvent::FocusOut: record({{"ev", "focus"}, {"in", false}}); break;
      case QEvent::ActivationChange: record({{"ev", "active"}, {"child", child_}, {"active", isActive()}}); break;
      case QEvent::Close: record({{"ev", "close"}, {"child", child_}, {"popup", popup_}}); break;
      case QEvent::WindowStateChange:
        record({{"ev", "state"}, {"maximized", bool(windowStates() & Qt::WindowMaximized)},
                {"fullscreen", bool(windowStates() & Qt::WindowFullScreen)}});
        break;
      case QEvent::DevicePixelRatioChange:
        record({{"ev", "dpr"}, {"child", child_}, {"dpr", devicePixelRatio()}});
        break;
      default: break;
    }
    return QRasterWindow::event(e);
  }
  void keyPressEvent(QKeyEvent *e) override { key("press", e); }
  void keyReleaseEvent(QKeyEvent *e) override { key("release", e); }
  void mouseMoveEvent(QMouseEvent *e) override { mouse("move", e); }
  void mousePressEvent(QMouseEvent *e) override { mouse("press", e); }
  void mouseReleaseEvent(QMouseEvent *e) override { mouse("release", e); }
  void wheelEvent(QWheelEvent *e) override {
    record({{"ev", "wheel"}, {"child", child_}, {"dx", e->angleDelta().x()}, {"dy", e->angleDelta().y()},
            {"x", e->position().x()}, {"y", e->position().y()}});
  }

 private:
  void key(const char *type, QKeyEvent *e) {
    record({{"ev", "key"}, {"type", type}, {"key", e->key()}, {"text", e->text()},
            {"scan", qint64(e->nativeScanCode())}, {"active", isActive()}});
  }
  void mouse(const char *type, QMouseEvent *e) {
    record({{"ev", "mouse"}, {"type", type}, {"child", child_}, {"x", e->position().x()}, {"y", e->position().y()},
            {"button", int(e->button())}});
  }
  bool child_;
  bool animate_;
  bool popup_;
  int paints_ = 0;
};

// A refused or disconnected client is expected here: Qt reports the broken
// connection with qFatal(), which would abort() (a SIGABRT crash record in
// the system journal for every refusal test). Exit with a status instead.
void messageHandler(QtMsgType type, const QMessageLogContext &, const QString &message) {
  fprintf(stderr, "%s\n", qPrintable(message));
  if (type == QtFatalMsg) {
    record({{"ev", "fatal"}, {"message", message}});
    fflush(stderr);
    _exit(70);
  }
}

}  // namespace

int main(int argc, char **argv) {
  qInstallMessageHandler(messageHandler);
  const rlimit noCore{0, 0};
  setrlimit(RLIMIT_CORE, &noCore);  // a test client never writes a core file
  std::vector<std::string> args(argv, argv + argc);
  bool fork_child = false, wait_stdin = false;
  for (const auto &a : args) {
    if (a == "--fork-child") fork_child = true;
    if (a == "--wait-stdin") wait_stdin = true;
  }
  if (wait_stdin) {
    char line[64];
    if (!fgets(line, sizeof line, stdin)) return 3;
  }
  if (fork_child) {
    const pid_t child = fork();
    if (child < 0) return 4;
    if (child == 0) {
      std::vector<char *> cargs;
      for (auto &a : args)
        if (a != "--fork-child" && a != "--wait-stdin") cargs.push_back(a.data());
      cargs.push_back(nullptr);
      execv("/proc/self/exe", cargs.data());
      _exit(127);
    }
    int status = 0;
    while (waitpid(child, &status, 0) < 0) {}
    return WIFEXITED(status) ? WEXITSTATUS(status) : 128 + WTERMSIG(status);
  }

  QGuiApplication app(argc, argv);
  QString title = QStringLiteral("DNG-HOST test");
  QString out;
  QSize size(200, 150);
  QRect childRect;
  bool animate = false;
  bool popup = false;
  QPoint popupAt(10, 10);
  int titleDelay = 0;
  const QStringList a = app.arguments();
  for (int i = 1; i < a.size(); ++i) {
    if (a[i] == QLatin1String("--title") && i + 1 < a.size()) title = a[++i];
    else if (a[i] == QLatin1String("--out") && i + 1 < a.size()) out = a[++i];
    else if (a[i] == QLatin1String("--size") && i + 1 < a.size()) {
      const QStringList p = a[++i].split(QLatin1Char('x'));
      if (p.size() == 2) size = QSize(p[0].toInt(), p[1].toInt());
    } else if (a[i] == QLatin1String("--child") && i + 1 < a.size()) {
      const QStringList p = a[++i].split(QLatin1Char(','));
      if (p.size() == 4) childRect = QRect(p[0].toInt(), p[1].toInt(), p[2].toInt(), p[3].toInt());
    } else if (a[i] == QLatin1String("--animate")) animate = true;
    else if (a[i] == QLatin1String("--popup")) popup = true;
    else if (a[i] == QLatin1String("--popup-at") && i + 1 < a.size()) {
      const QStringList p = a[++i].split(QLatin1Char(','));
      if (p.size() == 2) popupAt = QPoint(p[0].toInt(), p[1].toInt());
    }
    else if (a[i] == QLatin1String("--title-delay") && i + 1 < a.size()) titleDelay = a[++i].toInt();
  }
  QFile file(out);
  if (!out.isEmpty() && file.open(QIODevice::Append | QIODevice::WriteOnly)) g_out = &file;
  record({{"ev", "start"}, {"ppid", qint64(getppid())}, {"platform", QGuiApplication::platformName()}});

  Window window(false, animate);
  // --title-delay: map untitled first, as the Gecko host does (host.js sets
  // "DNG-HOST <tag>" only after its IPC welcome, when the window exists).
  window.setTitle(titleDelay > 0 ? QStringLiteral("Gecko host") : title);
  if (titleDelay > 0)
    QTimer::singleShot(titleDelay, &window, [&window, title] {
      window.setTitle(title);
      record({{"ev", "titled"}});
    });
  window.resize(size);
  Window *child = nullptr;
  if (childRect.isValid()) {
    child = new Window(true, false);
    child->setParent(&window);
    child->setGeometry(childRect);
  }
  window.show();
  if (child) child->show();
  // A tooltip-type window: Qt maps it as an xdg_popup without a grab.
  Window *popupWindow = nullptr;
  if (popup) {
    popupWindow = new Window(true, false, true);
    popupWindow->setFlag(Qt::ToolTip);
    popupWindow->setTransientParent(&window);
    popupWindow->setGeometry(QRect(popupAt, QSize(50, 30)));
    QTimer::singleShot(300, popupWindow, [popupWindow] { popupWindow->show(); });
  }
  const int rc = app.exec();
  record({{"ev", "exit"}, {"rc", rc}});
  delete popupWindow;
  delete child;
  return rc;
}
