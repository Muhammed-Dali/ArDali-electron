#include "tor/tor_ui_widgets.h"
#include "i18n/i18n.h"

#include <QApplication>
#include <QHBoxLayout>
#include <QKeyEvent>
#include <QMouseEvent>
#include <QPainter>
#include <QPalette>
#include <QScreen>
#include <QVBoxLayout>

#include <algorithm>

namespace dalinira::tor {

namespace {

constexpr int kTorPopupWidth = 360;
constexpr int kTorPopupBaseHeight = 310;

bool isLightPalette() {
  const QPalette pal = qApp ? qApp->palette() : QPalette();
  return pal.color(QPalette::Window).lightness() > 128;
}

QString stateBadgeStyle(TorSessionState state) {
  QString bg = QStringLiteral("rgba(148, 163, 184, 0.22)");
  QString fg = QStringLiteral("#cbd5e1");
  switch (state) {
    case TorSessionState::Connected:
      bg = QStringLiteral("rgba(124, 77, 255, 0.28)");
      fg = QStringLiteral("#d8b4fe");
      break;
    case TorSessionState::Starting:
    case TorSessionState::Bootstrapping:
      bg = QStringLiteral("rgba(245, 158, 11, 0.24)");
      fg = QStringLiteral("#fcd34d");
      break;
    case TorSessionState::Failed:
      bg = QStringLiteral("rgba(239, 68, 68, 0.28)");
      fg = QStringLiteral("#fca5a5");
      break;
    case TorSessionState::Disabled:
    case TorSessionState::Disconnecting:
      break;
  }
  return QStringLiteral(
             "QLabel { background: %1; color: %2; border-radius: 9px; "
             "padding: 2px 9px; font-size: 11px; font-weight: 600; }")
      .arg(bg, fg);
}

}  // namespace

TorControlPopup::TorControlPopup(TorBrowserService *service, QWidget *parent)
    : QFrame(parent, Qt::ToolTip | Qt::FramelessWindowHint | Qt::NoDropShadowWindowHint), service_(service) {
  // Not Qt::Popup: on Wayland that is a grabbing xdg_popup, which the compositor refuses
  // unless the parent just received real input ("Failed to create grabbing popup"), so a
  // programmatic open (keyboard, automation, fail-closed state) showed nothing. Qt::ToolTip
  // is a non-grabbing xdg_popup on Wayland and override-redirect on X11 (like the translate
  // bubble): no activation, no attention flag. It still receives clicks inside its bounds;
  // dismissal (outside click, Escape, window move/resize/deactivate) is done by the event
  // filter below because no window-system grab closes it any more.
  setAttribute(Qt::WA_ShowWithoutActivating, true);
#if defined(Q_OS_UNIX)
  setAttribute(Qt::WA_X11DoNotAcceptFocus, true);
#endif
  setWindowModality(Qt::NonModal);
  setObjectName(QStringLiteral("torControlPopup"));
  setFixedWidth(kTorPopupWidth);
  setMinimumHeight(kTorPopupBaseHeight);
  setupUi();
  applyTheme();
  if (service_) {
    connect(service_, &TorBrowserService::stateChanged, this, [this](TorSessionState next, TorSessionState) {
      refreshState();
      if (next == TorSessionState::Connected && autoOpenTorTabOnConnect_ && service_->canOpenTorTab()) {
        autoOpenTorTabOnConnect_ = false;
        if (auto *btn = qobject_cast<TorToolbarButton *>(parentWidget())) btn->hidePopup();
        else hide();
        emit newTorTabRequested();
      } else if (next == TorSessionState::Disabled || next == TorSessionState::Failed) {
        autoOpenTorTabOnConnect_ = false;
      }
    });
    connect(service_, &TorBrowserService::bootstrapProgressChanged, this, [this] { refreshState(); });
    connect(service_, &TorBrowserService::failClosedNotified, this, [this] {
      autoOpenTorTabOnConnect_ = false;
      refreshState();
    });
    connect(service_, &TorBrowserService::errorOccurred, this, [this] { refreshState(); });
    connect(service_, &TorBrowserService::newIdentityCompleted, this, [this] { refreshState(); });
  }
  connect(&dalinira::i18n::LanguageManager::instance(),
          &dalinira::i18n::LanguageManager::languageChanged,
          this, &TorControlPopup::retranslateUi);
  refreshState();
  resize(kTorPopupWidth, kTorPopupBaseHeight);
}

void TorControlPopup::setupUi() {
  auto *root = new QVBoxLayout(this);
  root->setContentsMargins(18, 16, 18, 16);
  root->setSpacing(12);

  // Header row: title + real state pill
  auto *header = new QHBoxLayout();
  header->setSpacing(8);
  titleLabel_ = new QLabel(I18n::text(QStringLiteral("tor.network_title")), this);
  titleLabel_->setStyleSheet(QStringLiteral("font-size: 14px; font-weight: 700;"));
  stateBadgeLabel_ = new QLabel(TorBrowserService::localizedStateLabel(TorSessionState::Disabled), this);
  stateBadgeLabel_->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
  header->addWidget(titleLabel_, 1, Qt::AlignVCenter);
  header->addWidget(stateBadgeLabel_, 0, Qt::AlignRight | Qt::AlignVCenter);
  root->addLayout(header);

  // Enable / disable toggle row (OFF by default)
  auto *toggleRow = new QHBoxLayout();
  toggleRow->setSpacing(10);
  toggleLabel_ = new QLabel(I18n::text(QStringLiteral("tor.enable_mode")), this);
  toggleLabel_->setStyleSheet(QStringLiteral("font-size: 12.5px; font-weight: 600;"));
  enableToggle_ = new GlowToggleSwitch(this);
  enableToggle_->setChecked(false);
  connect(enableToggle_, &QAbstractButton::toggled, this, &TorControlPopup::onToggleClicked);
  toggleRow->addWidget(toggleLabel_, 1);
  toggleRow->addWidget(enableToggle_, 0);
  root->addLayout(toggleRow);

  // Real bootstrap progress bar (0-100%)
  bootstrapBar_ = new QProgressBar(this);
  bootstrapBar_->setRange(0, 100);
  bootstrapBar_->setValue(0);
  bootstrapBar_->setTextVisible(true);
  bootstrapBar_->setFormat(QStringLiteral("%p%"));
  bootstrapBar_->setFixedHeight(18);
  root->addWidget(bootstrapBar_);

  // Fixed 2-line slot so changing 0..100% bootstrap messages never shifts or
  // resizes the popup while Tor is connecting.
  bootstrapSummaryLabel_ = new QLabel(I18n::text(QStringLiteral("tor.summary_disabled_initial")), this);
  bootstrapSummaryLabel_->setWordWrap(true);
  bootstrapSummaryLabel_->setAlignment(Qt::AlignLeft | Qt::AlignTop);
  bootstrapSummaryLabel_->setFixedHeight(38);
  bootstrapSummaryLabel_->setStyleSheet(QStringLiteral("font-size: 11.5px; color: #94a3b8;"));
  root->addWidget(bootstrapSummaryLabel_);

  // Fail-closed / error banner (hidden unless failed-closed or error present)
  alertCard_ = new QFrame(this);
  alertCard_->setObjectName(QStringLiteral("torAlertCard"));
  alertCard_->setStyleSheet(QStringLiteral(
      "QFrame#torAlertCard { background: rgba(239, 68, 68, 0.16); "
      "border: 1px solid rgba(239, 68, 68, 0.45); border-radius: 8px; }"));
  auto *alertLayout = new QVBoxLayout(alertCard_);
  alertLayout->setContentsMargins(10, 8, 10, 8);
  alertLabel_ = new QLabel(alertCard_);
  alertLabel_->setWordWrap(true);
  alertLabel_->setStyleSheet(QStringLiteral("font-size: 11.5px; color: #fca5a5;"));
  alertLayout->addWidget(alertLabel_);
  alertCard_->hide();
  root->addWidget(alertCard_);

  // Action buttons: New Identity + New Tor Tab
  auto *actions = new QHBoxLayout();
  actions->setSpacing(8);
  newIdentityButton_ = new QPushButton(I18n::text(QStringLiteral("tor.new_identity")), this);
  newIdentityButton_->setEnabled(false);
  newIdentityButton_->setCursor(Qt::PointingHandCursor);
  connect(newIdentityButton_, &QPushButton::clicked, this, &TorControlPopup::onNewIdentityClicked);

  newTorTabButton_ = new QPushButton(I18n::text(QStringLiteral("tor.new_tor_tab")), this);
  newTorTabButton_->setEnabled(false);
  newTorTabButton_->setCursor(Qt::PointingHandCursor);
  connect(newTorTabButton_, &QPushButton::clicked, this, [this] {
    if (service_ && service_->canOpenTorTab()) {
      if (auto *btn = qobject_cast<TorToolbarButton *>(parentWidget())) btn->hidePopup();
      else hide();
      emit newTorTabRequested();
    }
  });

  actions->addWidget(newIdentityButton_, 1);
  actions->addWidget(newTorTabButton_, 1);
  root->addLayout(actions);

  identityInfoLabel_ = new QLabel(this);
  identityInfoLabel_->setWordWrap(true);
  identityInfoLabel_->setStyleSheet(QStringLiteral("font-size: 11px; color: #a78bfa;"));
  identityInfoLabel_->hide();
  root->addWidget(identityInfoLabel_);

  root->addStretch(1);

  // Explicit honest anonymity disclosure (never claims Tor Browser equivalence)
  anonymityNoticeLabel_ = new QLabel(TorBrowserService::honestAnonymityNotice(), this);
  anonymityNoticeLabel_->setWordWrap(true);
  anonymityNoticeLabel_->setStyleSheet(QStringLiteral(
      "font-size: 10.5px; color: #94a3b8; border-top: 1px solid rgba(148,163,184,0.2); padding-top: 10px;"));
  root->addWidget(anonymityNoticeLabel_);
}

void TorControlPopup::applyTheme() {
  const bool light = isLightPalette();
  const QString bg = light ? QStringLiteral("#ffffff") : QStringLiteral("#181825");
  const QString fg = light ? QStringLiteral("#111827") : QStringLiteral("#e2e8f0");
  const QString border = light ? QStringLiteral("#cbd5e1") : QStringLiteral("#313244");
  setStyleSheet(QStringLiteral(
                    "QFrame#torControlPopup { background: %1; color: %2; "
                    "border: 1px solid %3; border-radius: 12px; } "
                    "QProgressBar { border: 1px solid %3; border-radius: 6px; text-align: center; "
                    "font-size: 10.5px; background: rgba(148,163,184,0.12); } "
                    "QProgressBar::chunk { background: #7c4dff; border-radius: 5px; } "
                    "QPushButton { background: rgba(124,77,255,0.22); color: %2; "
                    "border: 1px solid rgba(124,77,255,0.45); border-radius: 7px; padding: 6px 10px; "
                    "font-size: 12px; font-weight: 600; } "
                    "QPushButton:disabled { background: rgba(148,163,184,0.12); color: #64748b; "
                    "border-color: rgba(148,163,184,0.2); }")
                    .arg(bg, fg, border));
}

void TorControlPopup::refreshState() {
  const TorSessionState st = service_ ? service_->state() : TorSessionState::Disabled;
  const int pct = service_ ? service_->bootstrapProgress() : 0;
  const bool connected = service_ && service_->isConnected();
  const bool canTab = service_ && service_->canOpenTorTab();

  stateBadgeLabel_->setText(TorBrowserService::localizedStateLabel(st));
  stateBadgeLabel_->setStyleSheet(stateBadgeStyle(st));

  updatingToggle_ = true;
  enableToggle_->setChecked(service_ && service_->isEnabled() && st != TorSessionState::Failed);
  updatingToggle_ = false;

  bootstrapBar_->setValue(pct);
  if (st == TorSessionState::Disabled) {
    bootstrapSummaryLabel_->setText(I18n::text(QStringLiteral("tor.summary_disabled")));
  } else if (st == TorSessionState::Connected) {
    bootstrapSummaryLabel_->setText(I18n::text(QStringLiteral("tor.summary_connected")).arg(pct));
  } else if (st == TorSessionState::Failed) {
    bootstrapSummaryLabel_->setText(I18n::text(QStringLiteral("tor.summary_failed")));
  } else {
    const QString summary = service_ ? service_->bootstrapSummary() : QString();
    bootstrapSummaryLabel_->setText(
        summary.isEmpty() ? I18n::text(QStringLiteral("tor.bootstrap_progress")).arg(pct)
                          : QStringLiteral("%1% — %2").arg(pct).arg(summary));
  }

  newIdentityButton_->setEnabled(connected);
  newTorTabButton_->setEnabled(canTab);

  if (service_ && service_->identityGeneration() > 0 && connected) {
    QString info = I18n::text(QStringLiteral("tor.active_identity")).arg(service_->identityGeneration());
    if (service_->lastNewNymRateLimited()) {
      info += I18n::text(QStringLiteral("tor.newnym_rate_limit_note"));
    }
    identityInfoLabel_->setText(info);
    identityInfoLabel_->show();
  } else {
    identityInfoLabel_->hide();
  }

  const bool alertWasVisible = !alertCard_->isHidden();
  const QString previousAlertText = alertLabel_->text();
  const QString failReason = service_ ? service_->failClosedReason() : QString();
  const QString err = service_ ? service_->lastError() : QString();
  // On X11/XWayland Tor can never start: say so up front and disable the
  // switch instead of letting a click silently bounce back.
  const QString unavailable = service_ ? service_->torTabsUnavailableReason() : QString();
  enableToggle_->setEnabled(unavailable.isEmpty() || (service_ && service_->isEnabled()));
  if (!unavailable.isEmpty() && st != TorSessionState::Connected) {
    alertLabel_->setText(unavailable);
    alertCard_->show();
  } else if (st == TorSessionState::Failed || !failReason.isEmpty() || !err.isEmpty()) {
    const QString msg = !failReason.isEmpty() ? failReason : err;
    alertLabel_->setText(I18n::text(QStringLiteral("tor.alert_fail_closed")).arg(msg));
    alertCard_->show();
  } else {
    alertLabel_->clear();
    alertCard_->hide();
  }
  const bool alertNowVisible = !alertCard_->isHidden();
  // Keep popup geometry completely stationary across 0..100% bootstrap updates;
  // only adjust height when an error/fail-closed alert appears, changes, or clears.
  if (alertNowVisible != alertWasVisible || (alertNowVisible && alertLabel_->text() != previousAlertText)) {
    if (layout()) layout()->activate();
    const int targetHeight = std::max(kTorPopupBaseHeight, sizeHint().height());
    if (height() != targetHeight) resize(kTorPopupWidth, targetHeight);
  }
}

void TorControlPopup::retranslateUi() {
  if (titleLabel_) titleLabel_->setText(I18n::text(QStringLiteral("tor.network_title")));
  if (toggleLabel_) toggleLabel_->setText(I18n::text(QStringLiteral("tor.enable_mode")));
  if (newIdentityButton_) newIdentityButton_->setText(I18n::text(QStringLiteral("tor.new_identity")));
  if (newTorTabButton_) newTorTabButton_->setText(I18n::text(QStringLiteral("tor.new_tor_tab")));
  if (anonymityNoticeLabel_) anonymityNoticeLabel_->setText(TorBrowserService::honestAnonymityNotice());
  refreshState();
}

void TorControlPopup::onToggleClicked(bool checked) {
  if (updatingToggle_ || !service_) return;
  if (checked) {
    autoOpenTorTabOnConnect_ = true;
    QString err;
    if (!service_->enableTor(&err)) {
      autoOpenTorTabOnConnect_ = false;
    }
  } else {
    autoOpenTorTabOnConnect_ = false;
    service_->disableTor();
  }
  refreshState();
}

void TorControlPopup::onNewIdentityClicked() {
  if (!service_ || !service_->isConnected()) return;
  emit newIdentityRequested();
  QString err;
  service_->requestNewIdentity({}, &err);
  refreshState();
}

// --- TorToolbarButton ---

TorToolbarButton::TorToolbarButton(TorBrowserService *service, QWidget *parent)
    : QToolButton(parent), service_(service) {
  setObjectName(QStringLiteral("torToolbarButton"));
  setToolButtonStyle(Qt::ToolButtonTextOnly);
  setCursor(Qt::PointingHandCursor);
  setToolTip(I18n::text(QStringLiteral("tor.toolbar_tooltip")));
  popup_ = new TorControlPopup(service_, this);
  connect(popup_, &TorControlPopup::newTorTabRequested, this, &TorToolbarButton::newTorTabRequested);
  connect(popup_, &TorControlPopup::newIdentityRequested, this, &TorToolbarButton::newIdentityRequested);
  connect(this, &QToolButton::clicked, this, &TorToolbarButton::togglePopup);

  if (service_) {
    connect(service_, &TorBrowserService::stateChanged, this, [this] { refreshAppearance(); });
    connect(service_, &TorBrowserService::bootstrapProgressChanged, this, [this] { refreshAppearance(); });
    connect(service_, &TorBrowserService::failClosedNotified, this, [this] { refreshAppearance(); });
  }
  connect(&dalinira::i18n::LanguageManager::instance(),
          &dalinira::i18n::LanguageManager::languageChanged,
          this, &TorToolbarButton::retranslateUi);
  refreshAppearance();
}

void TorToolbarButton::retranslateUi() {
  setToolTip(I18n::text(QStringLiteral("tor.toolbar_tooltip")));
  refreshAppearance();
}

void TorToolbarButton::refreshAppearance() {
  const TorSessionState st = service_ ? service_->state() : TorSessionState::Disabled;
  const int pct = service_ ? service_->bootstrapProgress() : 0;
  // Icon only, like the neighbouring toolbar buttons; the state shows in the
  // icon colour and the tooltip.
  QColor color(isLightPalette() ? QStringLiteral("#475569") : QStringLiteral("#cbd5e1"));
  QString state;
  if (st == TorSessionState::Connected) {
    color = QColor(QStringLiteral("#a855f7"));
    state = TorBrowserService::localizedStateLabel(st);
  } else if (st == TorSessionState::Starting || st == TorSessionState::Bootstrapping) {
    color = QColor(QStringLiteral("#f59e0b"));
    state = QStringLiteral("%1 %2%").arg(TorBrowserService::localizedStateLabel(st)).arg(pct);
  } else if (st == TorSessionState::Failed) {
    color = QColor(QStringLiteral("#ef4444"));
    state = TorBrowserService::localizedStateLabel(st);
  }

  constexpr int kSize = 64;
  QPixmap pixmap(kSize, kSize);
  pixmap.fill(Qt::transparent);
  {
    QPainter p(&pixmap);
    p.setRenderHint(QPainter::Antialiasing);
    const qreal s = kSize;
    p.setPen(QPen(color, s * 0.075, Qt::SolidLine, Qt::RoundCap));
    p.setBrush(Qt::NoBrush);
    p.drawEllipse(QPointF(s * 0.5, s * 0.5), s * 0.39, s * 0.39);
    p.drawArc(QRectF(s * 0.22, s * 0.22, s * 0.56, s * 0.56), -90 * 16, 180 * 16);
    p.drawArc(QRectF(s * 0.34, s * 0.34, s * 0.32, s * 0.32), -90 * 16, 180 * 16);
    p.setPen(Qt::NoPen);
    p.setBrush(color);
    p.drawPie(QRectF(s * 0.43, s * 0.43, s * 0.14, s * 0.14), -90 * 16, 180 * 16);
  }
  setToolButtonStyle(Qt::ToolButtonIconOnly);
  setIcon(QIcon(pixmap));
  setText(QString());
  const QString base = I18n::text(QStringLiteral("tor.toolbar_tooltip"));
  setToolTip(state.isEmpty() ? base : QStringLiteral("%1 — %2").arg(base, state));
  setAccessibleName(base);
  setStyleSheet(QString());
}

void TorToolbarButton::togglePopup() {
  if (!popup_) return;
  if (popup_->isVisible()) {
    hidePopup();
    return;
  }
  popup_->refreshState();
  popup_->resize(kTorPopupWidth, std::max(kTorPopupBaseHeight, popup_->sizeHint().height()));
  QPoint below = mapToGlobal(QPoint(width() - popup_->width(), height() + 6));
  if (const QScreen *s = screen()) {
    // Qt::Popup was clamped by BrowserWindow's popup filter; this window type is not.
    const QRect available = s->availableGeometry();
    below.setX(std::clamp(below.x(), available.left(),
                          std::max(available.left(), available.right() - popup_->width() + 1)));
    below.setY(std::clamp(below.y(), available.top(),
                          std::max(available.top(), available.bottom() - popup_->height() + 1)));
  }
  popup_->move(below);
  popup_->show();
  if (!dismissFilterInstalled_) {
    qApp->installEventFilter(this);
    dismissFilterInstalled_ = true;
  }
}

void TorToolbarButton::hidePopup() {
  if (popup_) popup_->hide();
  if (dismissFilterInstalled_) {
    qApp->removeEventFilter(this);
    dismissFilterInstalled_ = false;
  }
}

bool TorToolbarButton::eventFilter(QObject *watched, QEvent *event) {
  if (!dismissFilterInstalled_ || !popup_ || !popup_->isVisible()) return QToolButton::eventFilter(watched, event);
  switch (event->type()) {
    case QEvent::MouseButtonPress: {
      // Outside click closes, like the old popup grab; the press is not consumed. A press
      // on this button is left to togglePopup().
      const QPoint global = static_cast<QMouseEvent *>(event)->globalPosition().toPoint();
      const bool inPopup = popup_->frameGeometry().contains(global);
      const bool onButton = QRect(mapToGlobal(QPoint(0, 0)), size()).contains(global);
      if (!inPopup && !onButton) hidePopup();
      break;
    }
    case QEvent::KeyPress:
      if (static_cast<QKeyEvent *>(event)->key() == Qt::Key_Escape) {
        hidePopup();
        return true;
      }
      break;
    case QEvent::Move:
    case QEvent::Resize:
    case QEvent::WindowDeactivate:
    case QEvent::WindowStateChange:
      if (watched == window()) hidePopup();
      break;
    case QEvent::ApplicationStateChange:
      if (QGuiApplication::applicationState() != Qt::ApplicationActive) hidePopup();
      break;
    default:
      break;
  }
  return QToolButton::eventFilter(watched, event);
}

void TorToolbarButton::hideEvent(QHideEvent *event) {
  hidePopup();
  QToolButton::hideEvent(event);
}

// --- TorTabBanner ---

TorTabBanner::TorTabBanner(TorBrowserService *service, QWidget *parent)
    : QFrame(parent), service_(service) {
  setObjectName(QStringLiteral("torTabBanner"));
  auto *layout = new QHBoxLayout(this);
  layout->setContentsMargins(12, 5, 12, 5);
  layout->setSpacing(10);

  badgeLabel_ = new QLabel(I18n::text(QStringLiteral("tor.banner_badge")), this);
  badgeLabel_->setStyleSheet(QStringLiteral(
      "QLabel { background: #7c4dff; color: #ffffff; border-radius: 6px; "
      "padding: 2px 7px; font-size: 10.5px; font-weight: 700; }"));

  statusLabel_ = new QLabel(this);
  statusLabel_->setStyleSheet(QStringLiteral("font-size: 11.5px; font-weight: 600;"));

  noticeLabel_ = new QLabel(I18n::text(QStringLiteral("tor.banner_notice")), this);
  noticeLabel_->setStyleSheet(QStringLiteral("font-size: 11px; color: #c4b5fd;"));

  newIdentityButton_ = new QPushButton(I18n::text(QStringLiteral("tor.new_identity")), this);
  newIdentityButton_->setCursor(Qt::PointingHandCursor);
  newIdentityButton_->setStyleSheet(QStringLiteral(
      "QPushButton { background: rgba(124,77,255,0.28); color: #f5f3ff; "
      "border: 1px solid rgba(168,85,247,0.65); border-radius: 6px; padding: 3px 9px; "
      "font-size: 11px; font-weight: 600; }"));
  connect(newIdentityButton_, &QPushButton::clicked, this, [this] {
    emit newIdentityRequested();
    if (service_ && service_->isConnected()) {
      service_->requestNewIdentity();
    }
  });

  layout->addWidget(badgeLabel_, 0);
  layout->addWidget(statusLabel_, 0);
  layout->addWidget(noticeLabel_, 1);
  layout->addWidget(newIdentityButton_, 0);

  if (service_) {
    connect(service_, &TorBrowserService::stateChanged, this, [this] { refreshState(); });
    connect(service_, &TorBrowserService::bootstrapProgressChanged, this, [this] { refreshState(); });
    connect(service_, &TorBrowserService::failClosedNotified, this, [this] { refreshState(); });
    connect(service_, &TorBrowserService::newIdentityCompleted, this, [this] { refreshState(); });
  }
  connect(&dalinira::i18n::LanguageManager::instance(),
          &dalinira::i18n::LanguageManager::languageChanged,
          this, &TorTabBanner::retranslateUi);
  refreshState();
}

void TorTabBanner::retranslateUi() {
  if (badgeLabel_) badgeLabel_->setText(I18n::text(QStringLiteral("tor.banner_badge")));
  if (noticeLabel_) noticeLabel_->setText(I18n::text(QStringLiteral("tor.banner_notice")));
  if (newIdentityButton_) newIdentityButton_->setText(I18n::text(QStringLiteral("tor.new_identity")));
  refreshState();
}

void TorTabBanner::applyStyle(TorSessionState state) {
  if (state == TorSessionState::Failed) {
    setStyleSheet(QStringLiteral(
        "QFrame#torTabBanner { background: rgba(127, 29, 29, 0.92); "
        "border-bottom: 2px solid #ef4444; color: #fecaca; }"));
  } else {
    setStyleSheet(QStringLiteral(
        "QFrame#torTabBanner { background: rgba(46, 16, 101, 0.92); "
        "border-bottom: 2px solid #9333ea; color: #f3e8ff; }"));
  }
}

void TorTabBanner::refreshState() {
  const TorSessionState st = service_ ? service_->state() : TorSessionState::Disabled;
  applyStyle(st);
  const bool connected = service_ && service_->isConnected();
  newIdentityButton_->setEnabled(connected);
  if (st == TorSessionState::Failed) {
    statusLabel_->setText(I18n::text(QStringLiteral("tor.banner_fail_closed")));
  } else if (connected) {
    statusLabel_->setText(
        I18n::text(QStringLiteral("tor.banner_connected")).arg(qMax<quint64>(1, service_->identityGeneration())));
  } else {
    statusLabel_->setText(
        QStringLiteral("Tor %1 (%2%)").arg(TorBrowserService::localizedStateLabel(st)).arg(service_ ? service_->bootstrapProgress() : 0));
  }
}

}  // namespace dalinira::tor
