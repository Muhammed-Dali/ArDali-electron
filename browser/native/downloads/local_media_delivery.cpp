#include "local_media_delivery.h"
#include "local_media_player_page.h"
#include "download_desktop_actions.h"
#include <QTcpSocket>
#include <QTimer>
#include <QUuid>
#include <QFileInfo>
#include <QRegularExpression>
#include <memory>
#include <QSet>
#include <QProcess>
#include <QStandardPaths>
#include <QBuffer>
#include <QImageReader>
#include <QCoreApplication>
#include "i18n/i18n.h"

namespace {
QSet<QUrl> activePlayers;
}
LocalMediaDelivery::~LocalMediaDelivery() { activePlayers.remove(url_); }
bool LocalMediaDelivery::ownsPlayerUrl(const QUrl &url) { return activePlayers.contains(url.adjusted(QUrl::RemoveFragment)); }

LocalMediaDelivery::LocalMediaDelivery(QObject *parent) : QTcpServer(parent) {
  setMaxPendingConnections(16);
  connect(this, &QTcpServer::newConnection, this, &LocalMediaDelivery::acceptClient);
}

bool LocalMediaDelivery::open(const LocalMediaOpenRequest &request, bool embeddedFullscreen) {
  if (!LocalMediaRouting::isSafeDownloadedFile(request.path, request.allowedRoot) ||
      request.playerKind == LocalMediaPlayerKind::External) return false;
  allowedRoot_ = request.allowedRoot;
  media_.setFileName(QFileInfo(request.path).canonicalFilePath());
  if (!media_.open(QIODevice::ReadOnly) || !listen(QHostAddress::LocalHost, 0)) return false;
  token_ = QUuid::createUuid().toString(QUuid::Id128).toLatin1();
  url_ = QUrl(QStringLiteral("http://127.0.0.1:%1/%2/player").arg(serverPort()).arg(QString::fromLatin1(token_)));
  mime_ = LocalMediaRouting::detectedMimeType(media_.fileName(), {}).toLatin1();
  if (!mime_.startsWith("audio/") && !mime_.startsWith("video/") && mime_ != "application/ogg")
    mime_ = "application/octet-stream";
  QUrl mediaUrl(url_); mediaUrl.setPath(QStringLiteral("/%1/media").arg(QString::fromLatin1(token_)));
  // All assets are inert inline markup. The page has no local-file or remote-network access.
  html_ = LocalMediaPlayerPage::playerHtml(request, mediaUrl, true, {}, true).toUtf8();
  // Native engine bootstrap must own the element before this trusted page
  // starts playback (Gecko's typed bootstrap completes after document load).
  html_.replace(" autoplay ", " ");
  html_.replace("m.play().catch(()=>{});", R"JS((async () => {
    const nativePlay=m.play.bind(m);
    let ready=false;
    m.play=()=>ready ? nativePlay() : Promise.reject(new DOMException('Audio routing is starting. Retry Play.', 'InvalidStateError'));
    const readiness=async(timeout=1000)=>{
      const controller=new AbortController(), timer=setTimeout(()=>controller.abort(),timeout);
      try { return await fetch('audio-ready',{signal:controller.signal}); }
      finally { clearTimeout(timer); }
    };
    const deadline=Date.now()+10000;
    for (let attempt=0; attempt<40 && Date.now()<deadline; ++attempt) {
      try { const r=await readiness(Math.min(1000,Math.max(1,deadline-Date.now()))); if(r.status===204){ ready=true; m.dataset.audioReady='true'; m.play().catch(()=>{}); return; } } catch (_) {}
      await new Promise(resolve=>setTimeout(resolve,250));
    }
    console.error('[DaliNira DSP] Local playback readiness timed out; use Play to retry.');
    m.play=async()=>{
      const r=await readiness();
      if(r.status!==204) throw new DOMException('Audio routing is unavailable.', 'InvalidStateError');
      ready=true;
      m.dataset.audioReady='true';
      m.play=()=>nativePlay();
      return nativePlay();
    };
  })();)JS");
  if (embeddedFullscreen) {
    html_.replace(" playsinline ", " playsinline disablepictureinpicture ");
    // Keep Gecko's embedded widget in its Qt parent. A native Gecko chrome
    // fullscreen transition cannot fullscreen that foreign parent window.
    html_.replace("<head>", R"JS(<head><script>
let fullscreenRequests=Promise.resolve(), fullscreenSerial=0, fullscreenPending=0;
function applyEmbeddedFullscreen(on){
    if(document.documentElement.classList.contains('embedded-fullscreen')!==on){
      document.documentElement.classList.toggle('embedded-fullscreen',on);
      document.dispatchEvent(new Event('fullscreenchange'));
    }
}
window.__daliniraEmbeddedFullscreen = function(mode) {
  if(mode==='state' && fullscreenPending) return fullscreenRequests;
  const serial=++fullscreenSerial;
  const previous=document.documentElement.classList.contains('embedded-fullscreen');
  if(mode!=='state') applyEmbeddedFullscreen(mode==='on');
  ++fullscreenPending;
  fullscreenRequests=fullscreenRequests.catch(()=>{}).then(async()=>{
    try {
      const r=await fetch('fullscreen/'+mode,{method:'POST',headers:{'X-DaliNira-Player':'1'}});
      if(!r.ok) throw new Error('Fullscreen request refused');
      const on=(await r.text())==='1';
      if(serial===fullscreenSerial) applyEmbeddedFullscreen(on);
    } catch (_) { if(serial===fullscreenSerial) applyEmbeddedFullscreen(previous); }
    finally { --fullscreenPending; }
  });
  return fullscreenRequests;
};
document.addEventListener('keydown', e=>{ if(e.key==='Escape') window.__daliniraEmbeddedFullscreen('off'); });
setInterval(()=>{ if(document.documentElement.classList.contains('embedded-fullscreen')) window.__daliniraEmbeddedFullscreen('state'); },500);
</script>)JS");
  }
  html_.replace("media-src file: blob:", "media-src 'self' blob:");
  html_.replace("img-src data: file: https: http:", "img-src data:");
  html_.replace("style-src 'unsafe-inline'", "connect-src 'self'; base-uri 'none'; form-action 'none'; style-src 'unsafe-inline'");
  const QByteArray external = "<button type=\"button\" id=\"external-open\">@@EXTERNAL_LABEL@@</button><script>document.getElementById('external-open').onclick=()=>fetch('external',{method:'POST',headers:{'X-DaliNira-Player':'1'}});</script>";
  html_.replace("href=\"dalinira://audio-effects\"", "href=\"#\" onclick=\"fetch('effects',{method:'POST',headers:{'X-DaliNira-Player':'1'}});return false\"");
  html_.replace("</body>", external + "</body>");
  html_.replace("@@EXTERNAL_LABEL@@", dalinira::i18n::I18n::text(QStringLiteral("media_player.open_external")).toHtmlEscaped().toUtf8());
  html_.replace("</body>", R"JS(<script>
(() => {
  let attempts = 0;
  async function cover() {
    try {
      const response = await fetch('artwork', {cache:'no-store'});
      if (response.status === 202 && ++attempts < 24) { setTimeout(cover, 500); return; }
      if (!response.ok || response.status !== 200) return;
      const bytes = await response.blob();
      if (bytes.size > 2 * 1024 * 1024) return;
      const reader = new FileReader();
      reader.onload = () => {
        const img = document.getElementById('cover');
        img.onload = () => { img.style.display='block'; document.getElementById('cover-placeholder').style.display='none'; };
        img.src = reader.result;
      };
      reader.readAsDataURL(bytes);
    } catch (_) {}
  }
  cover();
})();
</script></body>)JS");
  activePlayers.insert(url_);
  QTimer::singleShot(0, this, &LocalMediaDelivery::extractArtwork);
  return true;
}
QUrl LocalMediaDelivery::playerUrl() const { return url_; }

void LocalMediaDelivery::extractArtwork() {
  const QString ffmpeg = QStandardPaths::findExecutable(QStringLiteral("ffmpeg"));
  if (ffmpeg.isEmpty() || !LocalMediaRouting::isSafeDownloadedFile(media_.fileName(), allowedRoot_)) return;
  // Force a recognized container demuxer: downloaded playlists must never
  // become an ffmpeg file/network traversal mechanism.
  const QHash<QByteArray, QString> formats{{"audio/mpeg", "mp3"}, {"audio/mp3", "mp3"},
    {"video/mp4", "mov"}, {"audio/mp4", "mov"}, {"video/webm", "matroska"},
    {"audio/webm", "matroska"}, {"video/x-matroska", "matroska"},
    {"audio/flac", "flac"}, {"audio/x-flac", "flac"}, {"audio/ogg", "ogg"},
    {"application/ogg", "ogg"}, {"video/ogg", "ogg"}};
  if (!formats.contains(mime_)) return;
  artworkPending_ = true;
  auto *process = new QProcess(this);
  auto bytes = std::make_shared<QByteArray>();
  process->setStandardInputFile(QProcess::nullDevice());
  process->setStandardErrorFile(QProcess::nullDevice());
  process->setProgram(ffmpeg);
  QString input = media_.fileName();
#ifdef Q_OS_LINUX
  // Reopen the validated descriptor, rather than resolving a path again if a
  // download is renamed/replaced while the asynchronous extractor starts.
  input = QStringLiteral("/proc/%1/fd/%2").arg(QCoreApplication::applicationPid()).arg(media_.handle());
#endif
  process->setArguments({"-nostdin", "-v", "error", "-max_alloc", "67108864", "-threads", "1",
    "-filter_threads", "1", "-max_pixels", "16777216", "-probesize", "2097152", "-analyzeduration", "2000000", "-protocol_whitelist", "file",
    "-f", formats.value(mime_), "-i", input, "-map", "0:v:0", "-frames:v", "1",
    "-vf", "scale=640:640:force_original_aspect_ratio=decrease", "-threads", "1",
    "-f", "image2pipe", "-c:v", "png", "pipe:1"});
  connect(process, &QProcess::readyReadStandardOutput, this, [process, bytes] {
    *bytes += process->readAllStandardOutput();
    if (bytes->size() > 2 * 1024 * 1024) { bytes->clear(); process->kill(); }
  });
  connect(process, &QProcess::errorOccurred, this, [this](QProcess::ProcessError) { artworkPending_ = false; });
  connect(process, qOverload<int, QProcess::ExitStatus>(&QProcess::finished), this,
          [this, process, bytes](int code, QProcess::ExitStatus status) {
    artworkPending_ = false;
    if (code == 0 && status == QProcess::NormalExit && !bytes->isEmpty() && bytes->size() <= 2 * 1024 * 1024) {
      QBuffer buffer(bytes.get()); buffer.open(QIODevice::ReadOnly);
      QImageReader reader(&buffer, "PNG");
      const QSize size = reader.size();
      if (size.isValid() && size.width() <= 640 && size.height() <= 640 && !reader.read().isNull()) artwork_ = *bytes;
    }
    process->deleteLater();
  });
  QTimer::singleShot(8000, process, [process] { if (process->state() != QProcess::NotRunning) process->kill(); });
  process->start();
}

void LocalMediaDelivery::acceptClient() {
  while (hasPendingConnections()) {
    auto *socket = nextPendingConnection();
    if (findChildren<QTcpSocket *>(QString{}, Qt::FindDirectChildrenOnly).size() > 32) {
      socket->abort(); socket->deleteLater(); continue;
    }
    socket->setReadBufferSize(16385);
    auto header = std::make_shared<QByteArray>();
    connect(socket, &QTcpSocket::disconnected, socket, &QObject::deleteLater);
    QTimer::singleShot(10000, socket, [socket] { if (!socket->property("answered").toBool()) socket->disconnectFromHost(); });
    connect(socket, &QTcpSocket::readyRead, socket, [this, socket, header] {
      if (socket->property("answered").toBool()) return;
      *header += socket->readAll();
      if (header->size() > 16384) { socket->disconnectFromHost(); return; }
      if (!header->contains("\r\n\r\n")) return;
      socket->setProperty("answered", true);
      const auto lines = header->split('\n');
      const auto request = lines.first().trimmed().split(' ');
      const auto finish = [socket](int status, const QByteArray &body = {}) {
        socket->write("HTTP/1.1 " + QByteArray::number(status) + " Response\r\nConnection: close\r\nContent-Length: " + QByteArray::number(body.size()) + "\r\n\r\n" + body);
        socket->disconnectFromHost();
      };
      if (request.size() != 3) { finish(400); return; }
      QHash<QByteArray, QByteArray> fields;
      for (qsizetype i = 1; i < lines.size(); ++i) {
        const int colon = lines[i].indexOf(':');
        if (colon > 0) {
          const auto key = lines[i].left(colon).trimmed().toLower();
          if (fields.contains(key)) { finish(400); return; }
          fields.insert(key, lines[i].mid(colon + 1).trimmed());
        }
      }
      const QByteArray host = "127.0.0.1:" + QByteArray::number(serverPort());
      const QByteArray origin = "http://" + host;
      if (fields.value("host") != host ||
          (fields.contains("origin") && fields.value("origin") != origin) ||
          fields.value("sec-fetch-site") == "cross-site") { finish(403); return; }
      const QByteArray prefix = '/' + token_ + '/';
      if (request[1].startsWith(prefix + "fullscreen/") && request[0] == "POST" && fields.value("x-dalinira-player") == "1") {
        const auto mode = request[1].mid((prefix + "fullscreen/").size());
        if (!fullscreenRequested || (mode != "on" && mode != "off" && mode != "state")) { finish(403); return; }
        finish(200, fullscreenRequested(mode == "state" ? -1 : mode == "on" ? 1 : 0) ? "1" : "0");
        return;
      }
      if (request[1] == prefix + "effects" && request[0] == "POST" && fields.value("x-dalinira-player") == "1") {
        finish(204);
        if (audioEffectsRequested) audioEffectsRequested();
        return;
      }
      if (request[1] == prefix + "external" && request[0] == "POST" && fields.value("x-dalinira-player") == "1") {
        // Exact capability and non-simple same-origin request; never run a downloaded program.
        const QString path = media_.fileName();
        finish(204);
        const QStringList mediaExtensions{QStringLiteral("mp3"), QStringLiteral("wav"), QStringLiteral("flac"), QStringLiteral("ogg"), QStringLiteral("opus"), QStringLiteral("m4a"), QStringLiteral("aac"), QStringLiteral("webm"), QStringLiteral("mp4"), QStringLiteral("mkv"), QStringLiteral("mov"), QStringLiteral("avi"), QStringLiteral("ogv"), QStringLiteral("wma"), QStringLiteral("wmv"), QStringLiteral("mpeg"), QStringLiteral("mpg")};
        if (!QFileInfo(path).isExecutable() && mediaExtensions.contains(QFileInfo(path).suffix().toLower()) &&
            LocalMediaRouting::detectedMimeType(path, {}).toLatin1() == mime_ &&
            (mime_.startsWith("audio/") || mime_.startsWith("video/") || mime_ == "application/ogg"))
          DownloadDesktopActions::openFile(path, allowedRoot_);
        return;
      }
      if (request[0] != "GET" && request[0] != "HEAD") { finish(405); return; }
      if (request[1] == prefix + "audio-ready") { finish(audioReady && audioReady() ? 204 : 202); return; }
      if (request[1] == prefix + "artwork") {
        if (artwork_.isEmpty()) { finish(artworkPending_ ? 202 : 404); return; }
        socket->write("HTTP/1.1 200 OK\r\nConnection: close\r\nContent-Type: image/png\r\nX-Content-Type-Options: nosniff\r\nCache-Control: no-store\r\nContent-Length: " + QByteArray::number(artwork_.size()) + "\r\n\r\n");
        if (request[0] == "GET") socket->write(artwork_);
        socket->disconnectFromHost();
        return;
      }
      const bool player = request[1] == prefix + "player";
      if (!player && request[1] != prefix + "media") { finish(404); return; }
      const qint64 size = player ? html_.size() : media_.size();
      qint64 start = 0, end = size - 1;
      const bool partial = !player && fields.contains("range");
      if (partial) {
        const auto match = QRegularExpression(QStringLiteral("^bytes=(\\d*)-(\\d*)$")).match(QString::fromLatin1(fields.value("range")));
        bool ok = false;
        if (!match.hasMatch() || (match.captured(1).isEmpty() && match.captured(2).isEmpty())) { finish(416); return; }
        if (match.captured(1).isEmpty()) {
          const qint64 suffix = match.captured(2).toLongLong(&ok);
          if (!ok || suffix <= 0) { finish(416); return; }
          start = qMax(qint64(0), size - suffix);
        } else {
          start = match.captured(1).toLongLong(&ok);
          if (!ok) { finish(416); return; }
          if (!match.captured(2).isEmpty()) {
            end = match.captured(2).toLongLong(&ok);
            if (!ok) { finish(416); return; }
            end = qMin(end, size - 1);
          }
        }
        if (start < 0 || start >= size || end < start) { finish(416); return; }
      }
      QByteArray response = partial ? "HTTP/1.1 206 Partial Content\r\n" : "HTTP/1.1 200 OK\r\n";
      response += "Connection: close\r\nCache-Control: no-store\r\nReferrer-Policy: no-referrer\r\nX-Content-Type-Options: nosniff\r\nCross-Origin-Resource-Policy: same-origin\r\nContent-Type: " + (player ? QByteArray("text/html; charset=utf-8") : mime_) + "\r\nContent-Length: " + QByteArray::number(qMax(qint64(0), end - start + 1)) + "\r\nAccept-Ranges: bytes\r\n";
      if (partial) response += "Content-Range: bytes " + QByteArray::number(start) + '-' + QByteArray::number(end) + '/' + QByteArray::number(size) + "\r\n";
      socket->write(response + "\r\n");
      if (request[0] == "HEAD") { socket->disconnectFromHost(); return; }
      if (player) { socket->write(html_); socket->disconnectFromHost(); return; }
      // Bounded streaming, with a per-client offset into the already-open descriptor.
      auto offset = std::make_shared<qint64>(start);
      const auto pump = [this, socket, offset, end] {
        while (*offset <= end && socket->bytesToWrite() < 128 * 1024) {
          if (!media_.seek(*offset)) { socket->abort(); return; }
          const auto bytes = media_.read(qMin(qint64(64 * 1024), end - *offset + 1));
          if (bytes.isEmpty()) { socket->abort(); return; }
          socket->write(bytes); *offset += bytes.size();
        }
        if (*offset > end) socket->disconnectFromHost();
      };
      connect(socket, &QTcpSocket::bytesWritten, socket, [pump](qint64) { pump(); });
      pump();
    });
  }
}
