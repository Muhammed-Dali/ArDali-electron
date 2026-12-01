#pragma once
// Security regression baseline (Phase A): every case records what DaliNira
// does now, against the secure behaviour.
//
//   PASS        the secure behaviour was observed
//   KNOWN_FAIL  a confirmed security failure, recorded in the baseline: it must
//               still fail. A fix makes it UNEXPECTED_PASS, and the baseline is
//               updated with the fix.
//   LIMITATION  documented engine or design behaviour, observed as documented
//   UNTESTED    cannot be run in this tier (the reason is given)
//   FAIL        anything else: a regression, or behaviour the baseline does
//               not know
//
// Exit status: 0 when every case is PASS, LIMITATION or UNTESTED; 3 when the
// only failures are the recorded KNOWN_FAILs; 1 on any FAIL or
// UNEXPECTED_PASS. A known failure is never reported as a pass.

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QString>

#include <iostream>
#include <vector>

namespace security_baseline {

enum class Expect { Pass, KnownFail, Limitation };

class Recorder {
 public:
  explicit Recorder(QString mode) : mode_(std::move(mode)) {}

  // secure: the secure behaviour was observed. For a Limitation case, pass
  // whether the documented behaviour was observed instead.
  void record(const QString &id, Expect expect, bool secure, const QString &what, const QString &detail = {}) {
    QString status;
    switch (expect) {
      case Expect::Pass: status = secure ? QStringLiteral("PASS") : QStringLiteral("FAIL"); break;
      case Expect::KnownFail: status = secure ? QStringLiteral("UNEXPECTED_PASS") : QStringLiteral("KNOWN_FAIL"); break;
      case Expect::Limitation: status = secure ? QStringLiteral("LIMITATION") : QStringLiteral("FAIL"); break;
    }
    add(id, status, what, detail);
  }
  void untested(const QString &id, const QString &what, const QString &reason) {
    add(id, QStringLiteral("UNTESTED"), what, reason);
  }
  int finish() const {
    QJsonObject summary{{"mode", mode_}};
    QJsonObject byStatus;
    for (const auto &c : cases_) {
      QJsonArray ids = byStatus.value(c.status).toArray();
      ids.append(c.id);
      byStatus.insert(c.status, ids);
    }
    summary.insert(QStringLiteral("cases"), byStatus);
    std::cout << "SECURITY-BASELINE " << QJsonDocument(summary).toJson(QJsonDocument::Compact).constData() << std::endl;
    bool unexpected = false, known = false;
    for (const auto &c : cases_) {
      unexpected = unexpected || c.status == QLatin1String("FAIL") || c.status == QLatin1String("UNEXPECTED_PASS");
      known = known || c.status == QLatin1String("KNOWN_FAIL");
    }
    if (unexpected) std::cout << "=== SECURITY BASELINE (" << mode_.toStdString() << "): UNEXPECTED RESULT ===" << std::endl;
    else if (known) std::cout << "=== SECURITY BASELINE (" << mode_.toStdString() << "): ONLY RECORDED KNOWN FAILURES (exit 3) ===" << std::endl;
    else std::cout << "=== SECURITY BASELINE (" << mode_.toStdString() << "): SECURE ===" << std::endl;
    return unexpected ? 1 : known ? 3 : 0;
  }

 private:
  struct Case { QString id, status, what, detail; };
  void add(const QString &id, const QString &status, const QString &what, const QString &detail) {
    cases_.push_back({id, status, what, detail});
    std::cout << "CASE " << id.toStdString() << ' ' << status.toStdString() << " | " << what.toStdString();
    if (!detail.isEmpty()) std::cout << " | " << detail.toStdString();
    std::cout << std::endl;
  }
  QString mode_;
  std::vector<Case> cases_;
};

}  // namespace security_baseline
