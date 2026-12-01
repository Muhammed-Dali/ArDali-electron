#pragma once

#include <QLabel>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QPushButton>
#include <QTcpServer>
#include <QTcpSocket>
#include <iostream>
#include "downloads/general_download_manager.h"
#include "downloads/media_download_page.h"
#include "engine/engine_backend.h"
#include "i18n/i18n.h"

// Integration evidence: a real HTTP transfer through the production manager,
// then the Downloads row's actual Open button. The button is activated through
// Qt; playback gestures and audio measurements remain the caller's job.
template <typename Wait>
bool downloadAndOpenAudioFixture(BrowserWindow &window, const QString &source,
                                const QString &targetDirectory, Wait wait) {
  const auto fail=[](const QString &message) {std::cerr << "Downloads fixture: " << message.toStdString() << std::endl;return false;};
  QFile input(source);
  if (!input.open(QIODevice::ReadOnly)) return fail("source unavailable");
  const QByteArray bytes=input.readAll();
  const QString name=QFileInfo(source).fileName();
  if(!QDir().mkpath(targetDirectory))return fail("private destination unavailable");
  QTcpServer server;
  if (!server.listen(QHostAddress::LocalHost)) return fail("HTTP listener unavailable");
  QObject::connect(&server,&QTcpServer::newConnection,&server,[&] {
    while(auto *socket=server.nextPendingConnection()) {
      QObject::connect(socket,&QTcpSocket::readyRead,socket,[socket,bytes] {
        const QByteArray request=socket->property("headers").toByteArray()+socket->readAll();
        socket->setProperty("headers",request);
        if(!request.contains("\r\n\r\n"))return;
        socket->write("HTTP/1.1 200 OK\r\nConnection: close\r\nContent-Length: "+
                      QByteArray::number(bytes.size())+"\r\n\r\n"+
                      (request.startsWith("HEAD ")?QByteArray():bytes));
        socket->disconnectFromHost();
      });
      QObject::connect(socket,&QTcpSocket::disconnected,socket,&QObject::deleteLater);
    }
  });
  auto *manager=window.services().profileService->downloadManager();
  GeneralDownloadRequest request;
  request.url=QUrl(QStringLiteral("http://127.0.0.1:%1/%2").arg(server.serverPort()).arg(name));
  request.suggestedFileName=name;request.targetDirectory=targetDirectory;
  request.allowParallel=false;request.connectionCount=1;
  request.sourceEngine=dalinira::engine::EngineBackend::selectedEngineType();
  const QUuid id=manager->enqueue(request);
  if(id.isNull() || !wait([&]{const auto state=manager->job(id).state;
      return state==GeneralDownloadState::Completed || state==GeneralDownloadState::Failed;},15000) ||
      manager->job(id).state!=GeneralDownloadState::Completed)return fail(QStringLiteral("transfer: %1 / %2").arg(manager->job(id).statusText,manager->job(id).errorText));
  QFile downloaded(manager->job(id).targetPath);
  if(!downloaded.open(QIODevice::ReadOnly) || downloaded.readAll()!=bytes)return fail("download bytes differ");
  downloaded.close();
  const int before=window.tabCount();
  window.showMediaDownloads(QUrl(QStringLiteral("http://127.0.0.1/fixture")),false);
  if(window.tabCount()!=before+1)return fail("Downloads tab not created");
  auto *page=window.findChild<MediaDownloadPage *>();
  if(!page)return fail("Downloads page not found");
  QPushButton *open=nullptr;
  for(auto *card:page->findChildren<QWidget *>(QStringLiteral("general-download-card"))) {
    auto *title=card->findChild<QLabel *>(QStringLiteral("general-download-title"));
    // Histories may contain an older same-named fixture from the previous
    // engine process. Match the actual target, never its display name alone.
    if(!title || title->toolTip()!=manager->job(id).targetPath)continue;
    for(auto *button:card->findChildren<QPushButton *>())
      if(button->text()==dalinira::i18n::I18n::text(QStringLiteral("menu.open")))open=button;
  }
  if(!open || !open->isEnabled())return fail("completed row Open unavailable");
  open->click();
  if(!wait([&]{return window.tabCount()==before+2;},10000))return fail("Open did not create player");
  window.closeTab(before); // Retire only the test's native Downloads tab.
  std::cout << "Downloads fixture: transferred " << bytes.size() << " bytes and activated Open for "
            << name.toStdString() << std::endl;
  return wait([&]{return window.tabCount()==before+1;},10000);
}
