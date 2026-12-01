#pragma once

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QPointer>
#include <QTimer>
#include <cstring>
#include <utility>

// Runs the existing LibreTranslate provider/TranslateService without opening
// a socket. Held replies exercise cancellation after extraction, before apply.
class TranslationNetworkFixture final : public QNetworkAccessManager {
  class Reply final : public QNetworkReply {
   public:
    Reply(const QNetworkRequest &request, QByteArray body, bool fail, QObject *parent)
        : QNetworkReply(parent), body_(std::move(body)), fail_(fail) {
      setRequest(request); setUrl(request.url()); setOperation(QNetworkAccessManager::PostOperation);
      setOpenMode(QIODevice::ReadOnly);
    }
    void complete() {
      if (isFinished()) return;
      setAttribute(QNetworkRequest::HttpStatusCodeAttribute, fail_ ? 500 : 200);
      setHeader(QNetworkRequest::ContentTypeHeader, QStringLiteral("application/json"));
      if (fail_) { setError(QNetworkReply::InternalServerError, QStringLiteral("fixture provider failure")); emit errorOccurred(error()); }
      setFinished(true); emit readyRead(); emit finished();
    }
    void abort() override {
      if (isFinished()) return;
      setError(QNetworkReply::OperationCanceledError, QStringLiteral("fixture canceled"));
      setFinished(true); emit errorOccurred(error()); emit finished();
    }
    qint64 bytesAvailable() const override { return body_.size() - offset_ + QIODevice::bytesAvailable(); }
   protected:
    qint64 readData(char *data, qint64 size) override {
      const auto count = qMin(size, qint64(body_.size() - offset_));
      if (count <= 0) return -1;
      std::memcpy(data, body_.constData() + offset_, size_t(count)); offset_ += count; return count;
    }
   private:
    QByteArray body_;
    qint64 offset_ = 0;
    bool fail_;
  };
 public:
  bool hold = false, fail = false;
  int requests = 0;
  qsizetype held() const { return pending_.size(); }
  void release() {
    const auto pending = std::exchange(pending_, {});
    for (const auto &reply : pending) if (reply) reply->complete();
  }
 protected:
  QNetworkReply *createRequest(Operation, const QNetworkRequest &request, QIODevice *outgoing) override {
    ++requests;
    const auto payload = QJsonDocument::fromJson(outgoing ? outgoing->readAll() : QByteArray{}).object();
    QJsonArray translated;
    for (const auto &text : payload.value(QStringLiteral("q")).toArray())
      translated.append(payload.value(QStringLiteral("target")).toString() + QLatin1Char(':') + text.toString());
    auto *reply = new Reply(request, QJsonDocument(QJsonObject{{"translatedText", translated}}).toJson(QJsonDocument::Compact), fail, this);
    if (hold) pending_.append(reply);
    else QTimer::singleShot(5, reply, [reply] { reply->complete(); });
    return reply;
  }
 private:
  QList<QPointer<Reply>> pending_;
};
