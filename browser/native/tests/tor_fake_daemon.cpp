// Test-only offline stand-in for C tor (-f <torrc>).
// Makes ZERO network connections. Binds only local Unix sockets named in torrc
// and implements Tor control-spec PROTOCOLINFO / SAFECOOKIE / AUTHENTICATE /
// SETEVENTS / GETINFO / SIGNAL SHUTDOWN for deterministic F2 tests.
#include "tor/tor_control_client.h"

#include <QCoreApplication>
#include <QFile>
#include <QLocalServer>
#include <QLocalSocket>
#include <QRandomGenerator>
#include <QRegularExpression>
#include <QTimer>

#include <csignal>
#include <fcntl.h>
#include <iostream>
#include <memory>
#include <sys/stat.h>
#include <unistd.h>

using dalinira::tor::TorControlClient;

namespace {

struct ConnState {
  QByteArray buf;
  QByteArray expectedClientHash;
  bool authed = false;
};

// SOCKS5 terminates at this fixture. The only permitted target is a fixed
// synthetic domain, and every HTTP response is generated locally.
void serveOfflinePage(QLocalSocket *socket) {
  enum class Stage { Greeting, Auth, Connect, Request };
  struct State {
    Stage stage = Stage::Greeting;
    QByteArray data;
  };
  auto state = std::make_shared<State>();
  QObject::connect(socket, &QLocalSocket::disconnected, socket, &QObject::deleteLater);
  QTimer::singleShot(10000, socket, &QLocalSocket::abort);
  QObject::connect(socket, &QLocalSocket::readyRead, socket, [socket, state] {
    auto &data = state->data;
    data += socket->readAll();
    if (data.size() > 16384) {
      socket->abort();
      return;
    }
    for (;;) {
      if (state->stage == Stage::Greeting) {
        if (data.size() < 2) return;
        const int count = static_cast<unsigned char>(data[1]);
        if (data.size() < 2 + count) return;
        if (data[0] != '\x05' || !data.sliced(2, count).contains('\x02')) {
          socket->write("\x05\xff", 2);
          socket->disconnectFromServer();
          return;
        }
        socket->write("\x05\x02", 2);
        data.remove(0, 2 + count);
        state->stage = Stage::Auth;
      } else if (state->stage == Stage::Auth) {
        if (data.size() < 2) return;
        const int usernameSize = static_cast<unsigned char>(data[1]);
        if (data.size() < 3 + usernameSize) return;
        const int passwordSize = static_cast<unsigned char>(data[2 + usernameSize]);
        if (data.size() < 3 + usernameSize + passwordSize) return;
        if (data[0] != '\x01' || usernameSize == 0 || passwordSize == 0) {
          socket->write("\x01\x01", 2);
          socket->disconnectFromServer();
          return;
        }
        socket->write("\x01\x00", 2);
        data.remove(0, 3 + usernameSize + passwordSize);
        state->stage = Stage::Connect;
      } else if (state->stage == Stage::Connect) {
        if (data.size() < 5) return;
        if (!data.startsWith(QByteArrayView("\x05\x01\x00\x03", 4))) {
          socket->write("\x05\x08\x00\x01\x00\x00\x00\x00\x00\x00", 10);
          socket->disconnectFromServer();
          return;
        }
        const int domainSize = static_cast<unsigned char>(data[4]);
        if (data.size() < 7 + domainSize) return;
        if (data.sliced(5, domainSize) != "tor-r7.invalid" || data[5 + domainSize] != '\0' ||
            data[6 + domainSize] != '\x50') {
          socket->write("\x05\x02\x00\x01\x00\x00\x00\x00\x00\x00", 10);
          socket->disconnectFromServer();
          return;
        }
        socket->write("\x05\x00\x00\x01\x00\x00\x00\x00\x00\x00", 10);
        data.remove(0, 7 + domainSize);
        state->stage = Stage::Request;
      } else {
        if (!data.contains("\r\n\r\n")) return;
        const bool next = data.startsWith("GET /next HTTP/");
        const bool first = data.startsWith("GET / HTTP/");
        QByteArray body;
        if (first || next) {
          body = "<!doctype html><meta charset=utf-8><title>";
          body += next ? "Tor r7 second document" : "Tor r7 first document";
          body += "</title><style>html,body{margin:0;height:100%;background:#1286c3;color:white}</style>"
                  "<h1>Offline DaliNira Tor</h1><a href=/next>Next</a>";
        }
        QByteArray reply = (first || next) ? "HTTP/1.1 200 OK\r\n" : "HTTP/1.1 404 Not Found\r\n";
        reply += "Content-Type: text/html; charset=utf-8\r\nCache-Control: no-store\r\nConnection: close\r\nContent-Length: ";
        reply += QByteArray::number(body.size()) + "\r\n\r\n" + body;
        socket->write(reply);
        socket->disconnectFromServer();
        return;
      }
    }
  });
}

volatile std::sig_atomic_t gGotTerm = 0;
bool gIgnoreTerm = false;

void handleSignal(int) {
  if (!gIgnoreTerm) {
    gGotTerm = 1;
  }
}

struct ParsedTorrc {
  QString socksPath;
  QString controlPath;
  QString cookiePath;
  bool disableNetwork = true;
};

ParsedTorrc parseTorrc(const QString &path) {
  ParsedTorrc out;
  QFile f(path);
  if (!f.open(QIODevice::ReadOnly)) return out;
  while (!f.atEnd()) {
    const QString line = QString::fromUtf8(f.readLine()).trimmed();
    if (line.isEmpty() || line.startsWith(QLatin1Char('#'))) continue;
    if (line.startsWith(QLatin1String("SocksPort unix:"))) {
      out.socksPath = line.mid(15).section(QLatin1Char(' '), 0, 0);
    } else if (line.startsWith(QLatin1String("ControlPort unix:"))) {
      out.controlPath = line.mid(17).section(QLatin1Char(' '), 0, 0);
    } else if (line.startsWith(QLatin1String("CookieAuthFile "))) {
      out.cookiePath = line.mid(15).trimmed();
    } else if (line.startsWith(QLatin1String("DisableNetwork "))) {
      out.disableNetwork = (line.mid(15).trimmed() != QLatin1String("0"));
    }
  }
  return out;
}

}  // namespace

int main(int argc, char *argv[]) {
  ::umask(0077);
  QCoreApplication app(argc, argv);
  const QString mode = qEnvironmentVariable("DALINIRA_FAKE_TOR_MODE", QStringLiteral("offline-stay-0"));
  gIgnoreTerm = (mode == QLatin1String("ignore-shutdown"));
  std::signal(SIGTERM, handleSignal);
  std::signal(SIGINT, handleSignal);

  if (mode == QLatin1String("crash-immediately")) {
    return 42;
  }

  QString torrcPath;
  for (int i = 1; i + 1 < argc; ++i) {
    if (QString::fromLocal8Bit(argv[i]) == QLatin1String("-f")) {
      torrcPath = QString::fromLocal8Bit(argv[i + 1]);
      break;
    }
  }
  const ParsedTorrc cfg = parseTorrc(torrcPath);
  if (cfg.controlPath.isEmpty() || cfg.cookiePath.isEmpty()) {
    std::cerr << "fake-tor: invalid torrc" << std::endl;
    return 2;
  }

  // Write 32-byte 0600 cookie file.
  QByteArray cookie(32, '\0');
  QRandomGenerator::system()->fillRange(reinterpret_cast<quint32 *>(cookie.data()), 8);
  {
    const QByteArray enc = QFile::encodeName(cfg.cookiePath);
    ::unlink(enc.constData());
    const int fd = ::open(enc.constData(), O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
    if (fd < 0 || ::write(fd, cookie.constData(), 32) != 32 || ::close(fd) != 0) {
      return 3;
    }
  }

  QLocalServer socksServer;
  if (mode != QLatin1String("no-socks-socket") && !cfg.socksPath.isEmpty()) {
    ::unlink(QFile::encodeName(cfg.socksPath).constData());
    socksServer.setSocketOptions(QLocalServer::UserAccessOption);
    if (!socksServer.listen(cfg.socksPath)) return 4;
    ::chmod(QFile::encodeName(cfg.socksPath).constData(), 0600);
    if (mode == QLatin1String("offline-page")) {
      QObject::connect(&socksServer, &QLocalServer::newConnection, &socksServer, [&] {
        while (auto *client = socksServer.nextPendingConnection()) serveOfflinePage(client);
      });
    }
  }

  QLocalServer controlServer;
  ::unlink(QFile::encodeName(cfg.controlPath).constData());
  controlServer.setSocketOptions(QLocalServer::UserAccessOption);
  if (!controlServer.listen(cfg.controlPath)) return 5;
  ::chmod(QFile::encodeName(cfg.controlPath).constData(), 0600);

  QTimer sigCheck;
  sigCheck.setInterval(50);
  QObject::connect(&sigCheck, &QTimer::timeout, &app, [&] {
    if (gGotTerm) app.quit();
  });
  sigCheck.start();

  QObject::connect(&controlServer, &QLocalServer::newConnection, &app, [&] {
    while (QLocalSocket *sock = controlServer.nextPendingConnection()) {
      auto state = std::make_shared<ConnState>();

      QObject::connect(sock, &QLocalSocket::readyRead, sock, [&, sock, state] {
        state->buf.append(sock->readAll());
        while (true) {
          const qsizetype lf = state->buf.indexOf('\n');
          if (lf < 0) break;
          QByteArray raw = state->buf.left(lf);
          state->buf.remove(0, lf + 1);
          if (raw.endsWith('\r')) raw.chop(1);
          const QString line = QString::fromUtf8(raw);

          if (line.startsWith(QLatin1String("PROTOCOLINFO"))) {
            if (mode == QLatin1String("null-auth-only")) {
              sock->write("250-PROTOCOLINFO 1\r\n250-AUTH METHODS=NULL\r\n250 OK\r\n");
            } else {
              sock->write("250-PROTOCOLINFO 1\r\n250-AUTH METHODS=COOKIE,SAFECOOKIE COOKIEFILE=\"" +
                          cfg.cookiePath.toUtf8() + "\"\r\n250-VERSION Tor=\"0.4.9.17-fake\"\r\n250 OK\r\n");
            }
          } else if (line.startsWith(QLatin1String("AUTHCHALLENGE SAFECOOKIE "))) {
            const QByteArray clientNonce = QByteArray::fromHex(line.mid(25).trimmed().toLatin1());
            QByteArray serverNonce(32, '\0');
            QRandomGenerator::system()->fillRange(reinterpret_cast<quint32 *>(serverNonce.data()), 8);
            QByteArray serverHash = TorControlClient::computeSafeCookieServerHash(cookie, clientNonce, serverNonce);
            if (mode == QLatin1String("bad-server-hash")) {
              serverHash[0] = static_cast<char>(serverHash[0] ^ 0xFF);
            }
            state->expectedClientHash = TorControlClient::computeSafeCookieClientHash(cookie, clientNonce, serverNonce);
            sock->write("250 AUTHCHALLENGE SERVERHASH=" + serverHash.toHex().toUpper() +
                        " SERVERNONCE=" + serverNonce.toHex().toUpper() + "\r\n");
          } else if (line.startsWith(QLatin1String("AUTHENTICATE "))) {
            const QByteArray given = QByteArray::fromHex(line.mid(13).trimmed().toLatin1());
            if ((!state->expectedClientHash.isEmpty() && given == state->expectedClientHash) || given == cookie) {
              state->authed = true;
              sock->write("250 OK\r\n");
              if (mode == QLatin1String("drop-control-after-auth")) {
                QTimer::singleShot(120, sock, [sock] { sock->abort(); });
              } else if (mode == QLatin1String("crash-after-auth")) {
                QTimer::singleShot(120, &app, [] { ::_exit(99); });
              }
            } else {
              sock->write("515 Authentication failed\r\n");
            }
          } else if (!state->authed) {
            sock->write("514 Authentication required\r\n");
          } else if (line.startsWith(QLatin1String("SETEVENTS"))) {
            sock->write("250 OK\r\n");
          } else if (line == QLatin1String("GETINFO version")) {
            sock->write("250-version=0.4.9.17-fake\r\n250 OK\r\n");
          } else if (line == QLatin1String("GETINFO status/bootstrap-phase")) {
            if (mode == QLatin1String("offline-stay-0") || cfg.disableNetwork) {
              sock->write("250-status/bootstrap-phase=NOTICE BOOTSTRAP PROGRESS=0 TAG=starting SUMMARY=\"Starting\"\r\n250 OK\r\n");
              if (mode == QLatin1String("offline-spoof-100")) {
                // Deliberately send 100% while DisableNetwork=1 to prove manager refuses Connected!
                sock->write("650 STATUS_CLIENT NOTICE BOOTSTRAP PROGRESS=100 TAG=done SUMMARY=\"Done\"\r\n");
              }
            } else {
              sock->write("250-status/bootstrap-phase=NOTICE BOOTSTRAP PROGRESS=25 TAG=loading_status SUMMARY=\"Loading\"\r\n250 OK\r\n");
              QTimer::singleShot(80, sock, [sock, mode, &app] {
                if (sock->state() != QLocalSocket::ConnectedState) return;
                sock->write("650 STATUS_CLIENT NOTICE BOOTSTRAP PROGRESS=100 TAG=done SUMMARY=\"Done\"\r\n");
                sock->flush();
                if (mode == QLatin1String("drop-control-after-connected")) {
                  QTimer::singleShot(150, sock, [sock] { sock->abort(); });
                } else if (mode == QLatin1String("crash-after-connected")) {
                  QTimer::singleShot(150, &app, [] { ::_exit(77); });
                } else if (mode == QLatin1String("liveness-down-after-connected")) {
                  QTimer::singleShot(150, sock, [sock] {
                    sock->write("650 NETWORK_LIVENESS DOWN\r\n");
                    sock->flush();
                  });
                }
              });
            }
          } else if (line == QLatin1String("SIGNAL SHUTDOWN")) {
            sock->write("250 OK\r\n");
            sock->flush();
            if (!gIgnoreTerm) {
              QTimer::singleShot(30, &app, &QCoreApplication::quit);
            }
          } else if (line == QLatin1String("SIGNAL NEWNYM")) {
            sock->write("250 OK\r\n");
          } else {
            sock->write("510 Unrecognized command\r\n");
          }
          sock->flush();
        }
      });
    }
  });

  return app.exec();
}
