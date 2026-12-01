// SingleInstance: one DaliNira per data directory; a later launch hands its
// pages over a user-only local socket. Engine-free, no display.
#include "core/single_instance.h"

#include <QCoreApplication>
#include <QElapsedTimer>
#include <QFile>
#include <QLocalSocket>
#include <QTemporaryDir>

#include <atomic>
#include <cstdio>
#include <cstring>
#include <iostream>
#include <thread>

#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

using dalinira::core::SingleInstance;

static int failures = 0;
#define CHECK(cond)                                                       \
  do {                                                                    \
    if (!(cond)) {                                                        \
      std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
      ++failures;                                                         \
    }                                                                     \
  } while (0)

namespace {

// Runs `forward` on another thread while this thread's event loop serves.
bool forwardServed(const QString &path, const SingleInstance::Request &request) {
  std::atomic<bool> done{false};
  bool accepted = false;
  std::thread client([&] {
    accepted = SingleInstance::forward(path, request, 3000);
    done = true;
  });
  QElapsedTimer timer;
  timer.start();
  while (!done && timer.elapsed() < 5000) QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
  client.join();
  QCoreApplication::processEvents();
  return accepted;
}

QByteArray rawExchange(const QString &path, const QByteArray &message) {
  std::atomic<bool> done{false};
  QByteArray reply;
  std::thread client([&] {
    QLocalSocket socket;
    socket.connectToServer(path);
    if (socket.waitForConnected(2000)) {
      socket.write(message);
      socket.waitForBytesWritten(2000);
      while (socket.waitForReadyRead(2000)) reply += socket.readAll();
    }
    done = true;
  });
  QElapsedTimer timer;
  timer.start();
  while (!done && timer.elapsed() < 8000) QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
  client.join();
  return reply;
}

// A socket file with no process behind it, as a crashed DaliNira leaves.
bool makeStaleSocket(const QString &path) {
  const int fd = ::socket(AF_UNIX, SOCK_STREAM, 0);
  if (fd < 0) return false;
  sockaddr_un address{};
  address.sun_family = AF_UNIX;
  const QByteArray native = QFile::encodeName(path);
  if (native.size() >= static_cast<int>(sizeof(address.sun_path))) return false;
  std::memcpy(address.sun_path, native.constData(), native.size());
  const bool bound = ::bind(fd, reinterpret_cast<sockaddr *>(&address), sizeof(address)) == 0;
  ::close(fd);
  return bound && QFile::exists(path);
}

}  // namespace

int main(int argc, char **argv) {
  QCoreApplication app(argc, argv);
  // Short: a Unix socket path holds at most 107 bytes.
  QTemporaryDir runtime(QStringLiteral("/tmp/dsi-XXXXXX"));
  CHECK(runtime.isValid());

  // The socket belongs to one data directory, inside the runtime directory.
  const QString pathA = SingleInstance::socketPath(QStringLiteral("/home/u/.local/share/A"), runtime.path());
  const QString pathB = SingleInstance::socketPath(QStringLiteral("/home/u/.local/share/B"), runtime.path());
  CHECK(!pathA.isEmpty() && pathA != pathB && pathA.startsWith(runtime.path() + QLatin1Char('/')));
  CHECK(pathA == SingleInstance::socketPath(QStringLiteral("/home/u/.local/share/A"), runtime.path()));
  CHECK(QFile::encodeName(pathA).size() < 107);
  CHECK(SingleInstance::socketPath(QString(), runtime.path()).isEmpty());

  // Command line: pages only, options and their values skipped.
  const QList<QUrl> urls = SingleInstance::urlsFromArguments(
      {QStringLiteral("dalinira-browser"), QStringLiteral("--wait-for-pid"), QStringLiteral("https://skipped.example/"),
       QStringLiteral("--onboarding"), QStringLiteral("https://www.youtube.com/watch?v=1"), QStringLiteral("example.org"),
       QStringLiteral("file:///etc/passwd"), QStringLiteral("javascript:alert(1)"), QStringLiteral("dalinira://newtab/"),
       QStringLiteral("/etc/hostname"), QStringLiteral("")});
  CHECK(urls.size() == 3);
  CHECK(urls.value(0) == QUrl(QStringLiteral("https://www.youtube.com/watch?v=1")));
  CHECK(urls.value(1).host() == QLatin1String("example.org"));
  CHECK(urls.value(2) == QUrl(QStringLiteral("dalinira://newtab/")));
  QStringList many{QStringLiteral("dalinira-browser")};
  for (int i = 0; i < 40; ++i) many << QStringLiteral("https://e%1.example/").arg(i);
  CHECK(SingleInstance::urlsFromArguments(many).size() == SingleInstance::kMaxUrls);

  // Messages: exactly one bounded line of the expected shape.
  const SingleInstance::Request request{{QUrl(QStringLiteral("https://github.com/")), QUrl(QStringLiteral("dalinira://newtab/"))}, QString()};
  const QByteArray encoded = SingleInstance::encode(request);
  const auto decoded = SingleInstance::decode(encoded);
  CHECK(decoded && decoded->urls == request.urls);
  CHECK(SingleInstance::decode(SingleInstance::encode({})) && SingleInstance::decode(SingleInstance::encode({}))->urls.isEmpty());
  for (const QByteArray &bad : {QByteArray(), QByteArray("{\"v\":1,\"urls\":[]}"), QByteArray("{\"v\":1,\"urls\":[]}\n\n"),
                                QByteArray("{\"v\":2,\"urls\":[]}\n"), QByteArray("{\"v\":1,\"urls\":[],\"x\":1}\n"),
                                QByteArray("{\"v\":1,\"urls\":\"https://a.example/\"}\n"), QByteArray("[1]\n"),
                                QByteArray("{\"v\":1,\"urls\":[\"file:///etc/passwd\"]}\n"),
                                QByteArray("{\"v\":1,\"urls\":[\"javascript:alert(1)\"]}\n"),
                                QByteArray("{\"v\":1,\"urls\":[\"https://\"]}\n"),
                                QByteArray("{\"v\":1,\"urls\":[7]}\n"), QByteArray("not json\n")})
    CHECK(!SingleInstance::decode(bad));
  QStringList tooMany;
  for (int i = 0; i <= SingleInstance::kMaxUrls; ++i) tooMany << QStringLiteral("\"https://e%1.example/\"").arg(i);
  CHECK(!SingleInstance::decode("{\"v\":1,\"urls\":[" + tooMany.join(QLatin1Char(',')).toUtf8() + "]}\n"));
  CHECK(!SingleInstance::decode(QByteArray(SingleInstance::kMaxMessageBytes + 1, ' ') + '\n'));

  // An installed web app's launch: its id (16 lowercase hex digits) only.
  const QString appId = QStringLiteral("0123456789abcdef");
  CHECK(SingleInstance::appIdFromArguments({QStringLiteral("dalinira-browser"), QStringLiteral("--app-id=") + appId}) == appId);
  CHECK(SingleInstance::appIdFromArguments({QStringLiteral("dalinira-browser"), QStringLiteral("--app-id=../../x")}).isEmpty());
  CHECK(SingleInstance::appIdFromArguments({QStringLiteral("dalinira-browser"), QStringLiteral("--app-id=0123456789ABCDEF")}).isEmpty());
  CHECK(SingleInstance::appIdFromArguments({QStringLiteral("--app-id=") + appId}).isEmpty());  // argv[0] is the program
  CHECK(SingleInstance::urlsFromArguments({QStringLiteral("dalinira-browser"), QStringLiteral("--app-id=") + appId}).isEmpty());
  const SingleInstance::Request appRequest{{}, appId};
  const auto appDecoded = SingleInstance::decode(SingleInstance::encode(appRequest));
  CHECK(appDecoded && appDecoded->appId == appId && appDecoded->urls.isEmpty());
  CHECK(decoded && decoded->appId.isEmpty());
  CHECK(!SingleInstance::encode(request).contains("\"app\""));
  for (const QByteArray &bad : {QByteArray("{\"v\":1,\"urls\":[],\"app\":\"0123\"}\n"),
                                QByteArray("{\"v\":1,\"urls\":[],\"app\":7}\n"),
                                QByteArray("{\"v\":1,\"urls\":[],\"app\":\"\"}\n"),
                                QByteArray("{\"v\":1,\"urls\":[],\"app\":\"0123456789abcdef\",\"x\":1}\n"),
                                QByteArray("{\"v\":1,\"app\":\"0123456789abcdef\",\"x\":[]}\n")})
    CHECK(!SingleInstance::decode(bad));

  // Nobody listens: a launch is not handed over (it becomes the instance).
  CHECK(!SingleInstance::forward(pathA, request, 500));

  // The first process listens; a later launch's pages reach it.
  SingleInstance first;
  QList<SingleInstance::Request> received;
  QObject::connect(&first, &SingleInstance::requestReceived,
                   [&](const SingleInstance::Request &r) { received.append(r); });
  CHECK(first.listen(pathA) && first.isListening());
  CHECK(forwardServed(pathA, request));
  CHECK(received.size() == 1 && received.value(0).urls == request.urls);
  CHECK(forwardServed(pathA, {}));
  CHECK(received.size() == 2 && received.value(1).urls.isEmpty());
  CHECK(forwardServed(pathA, appRequest));
  CHECK(received.size() == 3 && received.value(2).appId == appId);

  // A second listener for the same data directory is refused.
  SingleInstance second;
  CHECK(!second.listen(pathA));

  // Malformed or oversized input: refused, nothing emitted.
  CHECK(rawExchange(pathA, "{\"v\":1,\"urls\":[\"file:///etc/passwd\"]}\n") == "error\n");
  CHECK(rawExchange(pathA, "{\"v\":1,\"urls\":[]}\n{\"v\":1,\"urls\":[]}\n") == "error\n");
  CHECK(rawExchange(pathA, QByteArray(SingleInstance::kMaxMessageBytes + 16, 'x')).isEmpty());
  CHECK(received.size() == 3);

  // A socket left behind by a crashed process is replaced.
  const QString stale = SingleInstance::socketPath(QStringLiteral("/home/u/.local/share/C"), runtime.path());
  CHECK(makeStaleSocket(stale));
  CHECK(!SingleInstance::forward(stale, request, 500));
  SingleInstance recovered;
  CHECK(recovered.listen(stale));
  int recoveredCount = 0;
  QObject::connect(&recovered, &SingleInstance::requestReceived, [&](const SingleInstance::Request &) { ++recoveredCount; });
  CHECK(forwardServed(stale, request) && recoveredCount == 1);

  if (failures) {
    std::fprintf(stderr, "%d single-instance check(s) failed\n", failures);
    return 1;
  }
  std::cout << "PASS single-instance: socket per data directory, bounded handoff, stale socket recovery" << std::endl;
  return 0;
}
