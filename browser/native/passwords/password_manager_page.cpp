Warning: truncated output (original token count: 19265)
Total output lines: 1149

#include "password_manager_page.h"
#include "credential_vault_manager.h"

#include <QClipboard>
#include <QAbstractButton>
#include <QCheckBox>
#include <QComboBox>
#include <QAction>
#include <QDialog>
#include <QDialogButtonBox>
#include <QFormLayout>
#include <QFileDialog>
#include <QGridLayout>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QInputDialog>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMessageBox>
#include <QMenu>
#include <QPushButton>
#include <QPainter>
#include <QPainterPath>
#include <QPixmap>
#include <QRandomGenerator>
#include <QRegularExpression>
#include <QResizeEvent>
#include <QScrollArea>
#include <QScrollBar>
#include <QSettings>
#include <QSpinBox>
#include <QStandardPaths>
#include <QStyle>
#include <QStyleOptionButton>
#include <QTimer>
#include <QToolButton>
#include <QUrl>
#include <QVBoxLayout>
#include <QEventLoop>
#include <QFontDatabase>
#include <QFontMetrics>
#include <QFutureWatcher>
#include <memory>
#include <QPointer>
#include <QtConcurrentRun>

#include <algorithm>
#include <functional>
#include <QMouseEvent>
#include "i18n/i18n.h"

namespace {
class ConsentCard final : public QFrame {
 public:
  using QFrame::QFrame;

  QSize sizeHint() const override {
    if (layout()) {
      return layout()->sizeHint();
    }
    return QFrame::sizeHint();
  }

  QSize minimumSizeHint() const override {
    if (layout()) {
      return layout()->sizeHint();
    }
    return QFrame::minimumSizeHint();
  }
};

class UnlockCard final : public QFrame {
 public:
  using QFrame::QFrame;

  QSize sizeHint() const override {
    const QSize content = layout() ? layout()->sizeHint() : QFrame::sizeHint();
    return QSize(480, content.height());
  }

  QSize minimumSizeHint() const override {
    const QSize content = layout() ? layout()->minimumSize() : QFrame::minimumSizeHint();
    return QSize(0, content.height());
  }
};

class PasswordToolbar final : public QWidget {
 public:
  using QWidget::QWidget;

  void setControls(QWidget *vault, QWidget *search, QWidget *add, QWidget *lock, QWidget *options) {
    vault_ = vault;
    search_ = search;
    add_ = add;
    lock_ = lock;
    options_ = options;
    grid_ = new QGridLayout(this);
    grid_->setContentsMargins(0, 0, 0, 0);
    grid_->setHorizontalSpacing(8);
    grid_->setVerticalSpacing(8);
    rebuild(width() < 560);
  }

 protected:
  void resizeEvent(QResizeEvent *event) override {
    QWidget::resizeEvent(event);
    rebuild(event->size().width() < 560);
  }

 private:
  void rebuild(bool compact) {
    if (!grid_ || (laidOut_ && compact_ == compact)) return;
    compact_ = compact;
    laidOut_ = true;
    for (QWidget *widget : {vault_, search_, add_, lock_, options_}) grid_->removeWidget(widget);
    for (int column = 0; column < 5; ++column) grid_->setColumnStretch(column, 0);
    if (compact) {
      grid_->addWidget(vault_, 0, 0);
      grid_->addWidget(search_, 0, 1, 1, 4);
      grid_->addWidget(add_, 1, 1);
      grid_->addWidget(lock_, 1, 2);
      grid_->addWidget(options_, 1, 3);
      grid_->setColumnStretch(0, 1);
    } else {
      grid_->addWidget(vault_, 0, 0);
      grid_->addWidget(search_, 0, 1);
      grid_->addWidget(add_, 0, 2);
      grid_->addWidget(lock_, 0, 3);
      grid_->addWidget(options_, 0, 4);
      grid_->setColumnStretch(1, 1);
    }
    updateGeometry();
  }

  QGridLayout *grid_ = nullptr;
  QWidget *vault_ = nullptr;
  QWidget *search_ = nullptr;
  QWidget *add_ = nullptr;
  QWidget *lock_ = nullptr;
  QWidget *options_ = nullptr;
  bool compact_ = false;
  bool laidOut_ = false;
};

class ConsentLabel final : public QLabel {
 public:
  explicit ConsentLabel(const QString &text, std::function<void()> onClick, QWidget *parent = nullptr)
      : QLabel(text, parent), onClick_(std::move(onClick)) {
    setObjectName(QStringLiteral("vault-consent-label"));
    setWordWrap(true);
    setTextInteractionFlags(Qt::NoTextInteraction);
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
    setStyleSheet(QStringLiteral("QLabel#vault-consent-label { color:#cbd5e1; font-size:13px; line-height:1.4; } QLabel#vault-consent-label:disabled { color:#65717c; }"));
  }

 protected:
  void mousePressEvent(QMouseEvent *event) override {
    if (event->button() == Qt::LeftButton && isEnabled() && onClick_) {
      onClick_();
      event->accept();
      return;
    }
    QLabel::mousePressEvent(event);
  }

 private:
  std::function<void()> onClick_;
};

class ConsentCheckBox final : public QCheckBox {
 public:
  explicit ConsentCheckBox(const QString &text, QWidget *parent = nullptr)
      : QCheckBox(text, parent) {
    setFixedSize(18, 20);
    setCursor(Qt::PointingHandCursor);
    setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
  }

  void setCompanionLabel(ConsentLabel *label) {
    companionLabel_ = label;
    if (companionLabel_) {
      companionLabel_->setEnabled(isEnabled());
      companionLabel_->setToolTip(toolTip());
      companionLabel_->setCursor(isEnabled() ? Qt::PointingHandCursor : Qt::ArrowCursor);
    }
  }

  ConsentLabel *companionLabel() const { return companionLabel_; }

  QSize sizeHint() const override { return QSize(18, 20); }
  QSize minimumSizeHint() const override { return QSize(18, 20); }

 protected:
  void changeEvent(QEvent *event) override {
    QCheckBox::changeEvent(event);
    if (event->type() == QEvent::EnabledChange) {
      if (companionLabel_) {
        companionLabel_->setEnabled(isEnabled());
        companionLabel_->setCursor(isEnabled() ? Qt::PointingHandCursor : Qt::ArrowCursor);
      }
      update();
    } else if (event->type() == QEvent::ToolTipChange) {
      if (companionLabel_) {
        companionLabel_->setToolTip(toolTip());
      }
    }
  }

  void paintEvent(QPaintEvent *) override {
    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing);

    // 18x18 indicator placed at (0, 1) to align with the first line of companion label text
    const QRect indicator(0, 1, 18, 18);
    const bool enabled = isEnabled();
    const bool checked = isChecked();

    QColor borderColor;
    QColor bgColor;

    if (checked) {
      borderColor = enabled ? QColor(QStringLiteral("#16b8e7")) : QColor(QStringLiteral("#0e6782"));
      bgColor = enabled ? QColor(QStringLiteral("#16b8e7")) : QColor(QStringLiteral("#0e6782"));
    } else {
      borderColor = enabled ? QColor(QStringLiteral("#64748b")) : QColor(QStringLiteral("#334155"));
      bgColor = enabled ? QColor(QStringLiteral("#080d15")) : QColor(QStringLiteral("#0a0f18"));
    }

    painter.setPen(QPen(borderColor, 1.2));
    painter.setBrush(bgColor);
    painter.drawRoundedRect(indicator.adjusted(0, 0, -1, -1), 4, 4);

    if (checked) {
      QPen tick(enabled ? QColor(QStringLiteral("#062632")) : QColor(QStringLiteral("#041820")));
      tick.setWidthF(2.1);
      tick.setCapStyle(Qt::RoundCap);
      tick.setJoinStyle(Qt::RoundJoin);
      painter.setPen(tick);
      painter.setBrush(Qt::NoBrush);

      QPainterPath path;
      path.moveTo(indicator.left() + 3.8, indicator.center().y());
      path.lineTo(indicator.left() + 6.8, indicator.bottom() - 4.2);
      path.lineTo(indicator.right() - 3.8, indicator.top() + 4.2);
      painter.drawPath(path);
    }
  }

 private:
  ConsentLabel *companionLabel_ = nullptr;
};

QIcon passwordVisibilityIcon(bool visible) {
  QPixmap pixmap(20, 20); pixmap.fill(Qt::transparent);
  QPainter painter(&pixmap); painter.setRenderHint(QPainter::Antialiasing);
  QPen pen(QColor(QStringLiteral("#c7d2df"))); pen.setWidthF(1.7); painter.setPen(pen); painter.setBrush(Qt::NoBrush);
  painter.drawEllipse(QRectF(3, 6, 14, 8)); painter.setBrush(QColor(QStringLiteral("#c7d2df"))); painter.drawEllipse(QRectF(8, 8, 4, 4));
  if (!visible) { QPen slash(QColor(QStringLiteral("#c7d2df"))); slash.setWidthF(2.0); painter.setPen(slash); painter.drawLine(QPointF(3.5, 3.5), QPointF(16.5, 16.5)); }
  return QIcon(pixmap);
}

QLineEdit *passwordField(QWidget *parent) {
  auto *field = new QLineEdit(parent); field->setEchoMode(QLineEdit::Password); field->setMaxLength(256);
  auto *toggle = field->addAction(passwordVisibilityIcon(false), QLineEdit::TrailingPosition);
  toggle->setToolTip(I18n::text(QStringLiteral("passwords.show_password")));
  QObject::connect(toggle, &QAction::triggered, field, [field, toggle] {
    const bool makeVisible = field->echoMode() != QLineEdit::Normal;
    field->setEchoMode(makeVisible ? QLineEdit::Normal : QLineEdit::Password);
    toggle->setIcon(passwordVisibilityIcon(makeVisible));
    toggle->setToolTip(makeVisible ? I18n::text(QStringLiteral("passwords.hide_password")) : I18n::text(QStringLiteral("passwords.show_password")));
    if (makeVisible) QTimer::singleShot(15000, field, [field, toggle] {
      if (field->echoMode() != QLineEdit::Normal) return;
      field->setEchoMode(QLineEdit::Password); toggle->setIcon(passwordVisibilityIcon(false)); toggle->setToolTip(I18n::text(QStringLiteral("passwords.show_password")));
    });
  });
  return field;
}
QString generatedPassword(int length, bool upper, bool lower, bool digits, bool symbols) {
  QString alphabet;
  if (upper) alphabet += QStringLiteral("ABCDEFGHJKLMNPQRSTUVWXYZ");
  if (lower) alphabet += QStringLiteral("abcdefghijkmnopqrstuvwxyz");
  if (digits) alphabet += QStringLiteral("23456789");
  if (symbols) alphabet += QStringLiteral("!@#$%^&*_-+=");
  if (alphabet.isEmpty()) return {};
  QString result; result.reserve(length);
  auto *rng = QRandomGenerator::system();
  for (int index = 0; index < length; ++index) result += alphabet.at(rng->bounded(alphabet.size()));
  return result;
}

QIcon genericSiteIcon() {
  QPixmap pixmap(32, 32); pixmap.fill(Qt::transparent);
  QPainter painter(&pixmap); painter.setRenderHint(QPainter::Antialiasing);
  painter.setPen(Qt::NoPen); painter.setBrush(QColor(QStringLiteral("#4d8fc8"))); painter.drawEllipse(QRectF(2, 2, 28, 28));
  QFont font = painter.font(); font.setBold(true); font.setPixelSize(10); painter.setFont(font);
  painter.setPen(Qt::white); painter.drawText(pixmap.rect(), Qt::AlignCenter, QStringLiteral("WW"));
  return QIcon(pixmap);
}

QIcon recordActionIcon(const QString &action) {
  QPixmap pixmap(18, 18); pixmap.fill(Qt::transparent);
  QPainter painter(&pixmap); painter.setRenderHint(QPainter::Antialiasing);
  QPen pen(QColor(QStringLiteral("#d6e1ec"))); pen.setWidthF(1.6); painter.setPen(pen); painter.setBrush(Qt::NoBrush);
  if (action == QLatin1String("edit")) {
    painter.drawLine(QPointF(4, 13.5), QPointF(13.5, 4)); painter.drawLine(QPointF(4, 13.5), QPointF(7.2, 12.7));
    painter.drawLine(QPointF(12.2, 3.8), QPointF(14.2, 5.8));
  } else if (action == QLatin1String("copy")) {
    painter.drawRoundedRect(QRectF(6, 3, 8, 10), 1.2, 1.2); painter.drawRoundedRect(QRectF(3, 6, 8, 9), 1.2, 1.2);
  } else {
    painter.drawLine(QPointF(4, 5), QPointF(14, 5)); painter.drawLine(QPointF(7, 3), QPointF(11, 3)); painter.drawRoundedRect(QRectF(5.5, 5.5, 7, 9), 1.0, 1.0);
    painter.drawLine(QPointF(8, 7.5), QPointF(8, 12.5)); painter.drawLine(QPointF(11, 7.5), QPointF(11, 12.5));
  }
  return QIcon(pixmap);
}

QIcon themedIcon(const QStringList &names, const QIcon &fallback = {}) {
  for (const QString &name : names) {
    const QIcon icon = QIcon::fromTheme(name);
    if (!icon.isNull()) return icon;
  }
  return fallback;
}
}

PasswordManagerPage::PasswordManagerPage(CredentialVaultManager *vault,
                                         bool privateBrowsing,
                                         QWidget *parent)
    : QWidget(parent), vault_(vault), privateBrowsing_(privateBrowsing) {
  setObjectName(QStringLiteral("password-manager-page"));
  setStyleSheet(QStringLiteral(R"(
    #password-manager-page { background:#090d15; color:#eef4ff; }
    #password-manager-page QLabel { color:#cbd5e1; }
    #password-manager-page QLineEdit, #password-manager-page QComboBox { background:#0b111b; color:#ffffff; border:1px solid #334155; border-radius:10px; min-height:38px; padding:0 12px; }
    #password-manager-page QLineEdit:focus, #password-manager-page QComboBox:focus { border:1px solid #38bdf8; }
    #password-manager-page QComboBox:hover, #password-manager-page QLineEdit:hover { border-color:#4b6078; }
    #password-manager-page QComboBox::drop-down { border:0; width:28px; }
    #password-manager-page QPushButton { border:0; border-radius:10px; background:#16b8e7; color:#00131b; font-weight:700; min-height:38px; padding:0 14px; }
    #password-manager-page QPushButton:hover { background:#41c8ef; border:1px solid #a5efff; }
    #password-manager-page QPushButton:pressed { background:#0891b2; border:2px solid #67e8f9; padding-top:2px; }
    #password-manager-page QPushButton:disabled { background:#16b8e7; color:#00131b; opacity:.45; }
    #password-manager-page QPushButton[ghost="true"] { background:#243044; color:#e5edf8; }
    #password-manager-page QPushButton[ghost="true"]:hover { background:#33435b; }
    #password-manager-page QPushButton[ghost="true"]:pressed { background:#182235; border:2px solid #7dd3fc; }
    #password-manager-page QPushButton[danger="true"] { background:#7f1d1d; color:#ffffff; }
    #password-manager-page QPushButton[danger="true"]:hover { background:#9f2929; }
    #password-manager-page QPushButton[danger="true"]:pressed { background:#601313; border:2px solid #f87171; }
    #password-manager-page QCheckBox { color:#cbd5e1; spacing:8px; }
    #password-manager-page QCheckBox:disabled { color:#65717c; }
    #password-manager-page QCheckBox::indicator { width:17px; height:17px; border:1px solid #64748b; border-radius:4px; background:#080d15; }
    #password-manager-page QCheckBox::indicator:checked { background:#16b8e7; border-color:#16b8e7; }
    #password-manager-page QListWidget { background:#0d141f; border:1px solid #263448; border-radius:12px; outline:0; padding:4px; color:#94a3b8; }
    #password-manager-page QListWidget::item { border-radius:9px; border-bottom:1px solid #1c2939; }
    #password-manager-page QListWidget::item:hover { background:#131e2c; }
    #password-manager-page QToolButton { color:#7dd3fc; background:transparent; border:0; font-weight:600; text-align:left; padding:3px 0; }
    #password-manager-page QToolButton[toolbarButton="true"] { color:#e8f2fb; background:#202c3e; border:1px solid #304158; border-radius:10px; min-height:38px; padding:0 11px; }
    #password-manager-page QToolButton[toolbarButton="true"]:hover { background:#2a3a50; border-color:#52708f; }
    #password-manager-page QToolButton[toolbarButton="true"]:pressed { background:#172235; border-color:#38bdf8; }
    #password-manager-page QToolButton[vaultSwitcher="true"] { color:#ffffff; background:#0b111b; border:1px solid #334155; border-radius:10px; min-height:38px; padding:0 12px; text-align:left; }
    #password-manager-page QToolButton[vaultSwitcher="true"]:hover { background:#101a28; border-color:#4b6078; }
    #password-manager-page QToolButton[vaultSwitcher="true"]:pressed { background:#09101a; border-color:#38bdf8; }
    #password-manager-page QToolButton[vaultSwitcher="true"]::menu-indicator { subcontrol-origin:padding; subcontrol-position:right center; right:10px; }
    #password-manager-page QToolButton[iconButton="true"] { background:transparent; border:1px solid transparent; border-radius:9px; min-width:34px; max-width:34px; min-height:34px; max-height:34px; padding:0; }
    #password-manager-page QToolButton[iconButton="true"]:hover { background:#223047; border-color:#3b506b; }
    #password-manager-page QToolButton[iconButton="true"]:pressed { background:#152033; border-color:#38bdf8; }
    #password-manager-page QToolButton[iconButton="true"][danger="true"] { color:#fca5a5; }
    #password-manager-page QToolButton[iconButton="true"][danger="true"]:hover { background:#4b1d24; border-color:#8f2e39; }
    #password-manager-page QFrame#vault-unlock-card { background:#101722; border:1px solid #29384c; border-radius:16px; }
    #password-manager-page QMenu { background:#111a27; color:#e5edf7; border:1px solid #334155; border-radius:10px; padding:6px; }
    #password-manager-page QMenu::item { min-height:30px; padding:4px 28px 4px 10px; border-radius:6px; }
    #password-manager-page QMenu::item:selected { background:#24344a; }
    #password-manager-page QMenu::item[danger="true"] { color:#fca5a5; }
    #password-manager-page QMenu::separator { height:1px; background:#334155; margin:6px 8px; }
  )"));
  auto *layout = new QVBoxLayout(this); layout->setContentsMargins(24, 24, 24, 24); layout->setSpacing(12);
  auto *kicker = new QLabel(I18n::text(QStringLiteral("passwords.secure_vault_kicker")), this); kicker->setStyleSheet("color:#aebdcd;font-size:12px;font-weight:600;"); layout->addWidget(kicker);
  auto *title = new QLabel(I18n::text(QStringLiteral("toolbar.passwords")), this); title->setStyleSheet("font-size:24px;font-weight:700;color:#eaf2ff;"); layout->addWidget(title);
  status_ = new QLabel(this); status_->setWordWrap(true); layout->addWidget(status_);
  connect(vault_, &CredentialVaultManager::lockStateChanged, this, &PasswordManagerPage::refresh);
  connect(vault_, &CredentialVaultManager::changed, this, &PasswordManagerPage::refresh);
  refresh();
}

void PasswordManagerPage::refresh() {
  while (auto *item = layout()->takeAt(3)) { if (item->widget()) item->widget()->deleteLater(); delete item; }
  if (privateBrowsing_) {
    showPrivateBrowsingNotice();
    return;
  }
  if (!vault_->exists()) {
    if (!QSettings().value(QStringLiteral("browser/passwords/experimentalConsentAccepted"), false).toBool()) showConsent(); else showSetup();
  } else if (vault_->isLocked()) showUnlock(); else showRecords();
  for (QAbstractButton *button : findChildren<QAbstractButton *>()) {
    button->setCursor(Qt::PointingHandCursor);
  }
  emit backupAvailabilityChanged();
}

void PasswordManagerPage::showPrivateBrowsingNotice() {
  status_->setText(I18n::text(QStringLiteral("passwords.incognito_mode")));
  auto *card = new QFrame(this);
  card->setObjectName(QStringLiteral("vault-private-notice-card"));
  card->setMinimumWidth(560);
  card->setMaximumWidth(680);
  card->setStyleSheet(QStringLiteral("QFrame#vault-private-notice-card{background:#181f2a;border:1px solid #2d3748;border-radius:16px;}"));
  auto *content = new QVBoxLayout(card);
  content->setContentsMargins(28, 24, 28, 24);
  content->setSpacing(12);

  auto *badge = new QLabel(I18n::text(QStringLiteral("passwords.private_window_badge")), card);
  badge->setStyleSheet(QStringLiteral("color:#38bdf8;font-weight:700;border:1px solid #0284c7;border-radius:10px;padding:3px 9px;"));
  content->addWidget(badge, 0, Qt::AlignLeft);

  auto *heading = new QLabel(I18n::text(QStringLiteral("passwords.unavailable_in_private")), card);
  heading->setStyleSheet(QStringLiteral("font-size:20px;font-weight:700;color:#eef4fb;"));
  content->addWidget(heading);

  auto *body = new QLabel(I18n::text(QStringLiteral("passwords.private_notice")), card);
  body->setWordWrap(true);
  body->setStyleSheet(QStringLiteral("color:#94a3b8;font-size:13px;line-height:1.5;"));
  content->addWidget(body);

  static_cast<QVBoxLayout *>(layout())->addWidget(card);
  layout()->addItem(new QSpacerItem(1, 1, QSizePolicy::Minimum, QSizePolicy::Expanding));
}

void PasswordManagerPage::setFaviconLookup(FaviconLookup lookup) {
  faviconLookup_ = std::move(lookup);
  refresh();
}

void PasswordManagerPage::requestCachedFavicon(QLabel *label, const QString &origin) {
  if (!label) return;
  label->setPixmap(genericSiteIcon().pixmap(32, 32));
  label->setProperty("faviconSource", QStringLiteral("generic"));
  if (!faviconLookup_) return;

  const QUrl pageUrl(origin);
  if (CredentialVault::canonicalHttpsOrigin(pageUrl) != origin) return;
  QPointer<QLabel> guardedLabel(label);
  faviconLookup_(
      pageUrl,
      [guardedLabel, origin](const QIcon &icon, const QUrl &iconPageUrl) {
        if (!guardedLabel || icon.isNull()) return;
        if (!iconPageUrl.isEmpty() && CredentialVault::canonicalHttpsOrigin(iconPageUrl) != origin) return;
        guardedLabel->setPixmap(icon.pixmap(32, 32));
        guardedLabel->setProperty("faviconSource", QStringLiteral("browser-cache"));
      });
}
void PasswordManagerPage::showConsent() {
  status_->setText(I18n::text(QStringLiteral("passwords.secure_vault_kicker")));
  auto *card = new ConsentCard(this);
  card->setObjectName(QStringLiteral("vault-consent-card"));
  card->setMinimumWidth(660);
  card->setMaximumWidth(720);
  card->setMinimumHeight(560);
  card->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Minimum);
  card->setStyleSheet(QStringLiteral("QFrame#vault-consent-card{background:#241b0d;border:1px solid #a16207;border-radius:18px;}"));

  auto *content = new QVBoxLayout(card);
  content->setContentsMargins(28, 24, 28, 24);
  content->setSpacing(0);

  auto *badge = new QLabel(I18n::text(QStringLiteral("passwords.experimental_badge")), card);
  badge->setStyleSheet(QStringLiteral("color:#ffd54a;font-weight:700;border:1px solid #d69a00;border-radius:10px;padding:3px 9px;"));
  content->addWidget(badge, 0, Qt::AlignLeft);
  content->addSpacing(10);

  auto *heading = new QLabel(I18n::text(QStringLiteral("passwords.enable_title")), card);
  heading->setStyleSheet(QStringLiteral("font-size:21px;font-weight:700;color:#eef4fb;"));
  content->addWidget(heading);
  content->addSpacing(8);

  auto *body = new QLabel(I18n::text(QStringLiteral("passwords.enable_intro")), card);
  body->setWordWrap(true);
  content->addWidget(body);
  content->addSpacing(12);

  auto *noticeToggle = new QToolButton(card);
  noticeToggle->setObjectName(QStringLiteral("vault-notice-toggle"));
  noticeToggle->setText(I18n::text(QStringLiteral("passwords.notice_scroll_hint")));
  noticeToggle->setCheckable(true);
  noticeToggle->setChecked(true);
  noticeToggle->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
  noticeToggle->setArrowType(Qt::DownArrow);
  content->addWidget(noticeToggle, 0, Qt::AlignLeft);
  content->addSpacing(8);

  auto *noticeScroll = new QScrollArea(card);
  noticeScroll->setObjectName(QStringLiteral("vault-notice-scroll"));
  noticeScroll->setWidgetResizable(true);
  noticeScroll->setFixedHeight(200);
  noticeScroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
  noticeScroll->setStyleSheet(QStringLiteral("QScrollArea{background:#17202b;border:1px solid #34506b;border-radius:10px;} QScrollBar:vertical{width:12px;background:#101722;border-radius:5px;} QScrollBar::handle:vertical{min-height:28px;background:#4a6580;border-radius:5px;}"));
  auto *notice = new QLabel(I18n::text(QStringLiteral("passwords.notice_body")), noticeScroll);
  notice->setObjectName(QStringLiteral("vault-notice"));
  notice->setWordWrap(true);
  notice->setAlignment(Qt::AlignTop | Qt::AlignLeft);
  notice->setStyleSheet(QStringLiteral("border:0;padding:12px;color:#e5d5b5;"));
  noticeScroll->setWidget(notice);
  content->addWidget(noticeScroll);

  connect(noticeToggle, &QToolButton::toggled, card, [noticeToggle, noticeScroll](bool shown) {
    noticeToggle->setArrowType(shown ? Qt::DownArrow : Qt::RightArrow);
    noticeScroll->setVisible(shown);
  });

  // Leave a little extra for platform layout rounding while keeping a clear
  // visual separation between the policy text and consent controls.
  content->addSpacing(16);

  // Checkbox container
  auto *checkboxSection = new QWidget(card);
  checkboxSection->setObjectName(QStringLiteral("vault-consent-checkbox-section"));
  auto *checkboxLayout = new QVBoxLayout(checkboxSection);
  checkboxLayout->setContentsMargins(0, 0, 0, 0);
  checkboxLayout->setSpacing(10); // Rule 6: İki checkbox satırı arasında 10 px dikey boşluk

  // Satır 1: Rule 2: Ayrı horizontal container
  auto *row1 = new QWidget(checkboxSection);
  row1->setObjectName(QStringLiteral("vault-consent-row-notice"));
  auto *rowLayout1 = new QHBoxLayout(row1);
  rowLayout1->setContentsMargins(0, 0, 0, 0);
  …7265 tokens truncated…er, &QPushButton::click);
  connect(disableAction, &QAction::triggered, disable, &QPushButton::click);
  connect(resetAction, &QAction::triggered, reset, &QPushButton::click);
  connect(deleteAction, &QAction::triggered, deleteVault, &QPushButton::click);

  static_cast<QVBoxLayout *>(layout())->addWidget(manager);
  layout()->addItem(new QSpacerItem(1, 1, QSizePolicy::Minimum, QSizePolicy::Expanding));
  populate(); connect(vaultPicker, &QComboBox::currentIndexChanged, this, [this, vaultPicker](int) { vault_->setActiveVault(vaultPicker->currentData().toString()); }); connect(search_, &QLineEdit::textChanged, this, populate); connect(toggleUsernames, &QPushButton::clicked, this, [this, toggleUsernames, toggleUsernamesAction, populate] { usernamesVisible_ = !usernamesVisible_; const QIcon icon = passwordVisibilityIcon(usernamesVisible_); toggleUsernames->setIcon(icon); toggleUsernames->setToolTip(usernamesVisible_ ? I18n::text(QStringLiteral("passwords.mask_usernames")) : I18n::text(QStringLiteral("passwords.show_usernames"))); toggleUsernamesAction->setIcon(icon); toggleUsernamesAction->setText(usernamesVisible_ ? I18n::text(QStringLiteral("passwords.mask_usernames")) : I18n::text(QStringLiteral("passwords.show_usernames"))); populate(); }); connect(add, &QPushButton::clicked, this, [this] { addCredential(); }); connect(newVault, &QPushButton::clicked, this, &PasswordManagerPage::createVault); connect(lock, &QPushButton::clicked, vault_, &CredentialVaultManager::lock);
  connect(autoLock, &QComboBox::currentIndexChanged, this, [this, autoLock](int) { vault_->setAutoLockTimeoutMs(autoLock->currentData().toInt()); });
  connect(changeMaster, &QPushButton::clicked, this, [this, changeMaster] { bool ok = false; const QString current = QInputDialog::getText(this, I18n::text(QStringLiteral("passwords.change_master")), I18n::text(QStringLiteral("passwords.current_master")), QLineEdit::Password, {}, &ok); if (!ok || current.isEmpty()) return; const QString next = QInputDialog::getText(this, I18n::text(QStringLiteral("passwords.change_master")), I18n::text(QStringLiteral("passwords.new_master")), QLineEdit::Password, {}, &ok); if (!ok || next.isEmpty()) return; changeMaster->setEnabled(false); status_->setText(I18n::text(QStringLiteral("passwords.changing_master"))); auto *watcher = new QFutureWatcher<bool>(this); connect(watcher, &QFutureWatcher<bool>::finished, this, [this, changeMaster, watcher] { const bool changed = watcher->result(); watcher->deleteLater(); changeMaster->setEnabled(true); status_->setText(changed ? I18n::text(QStringLiteral("passwords.master_changed")) : vault_->lastError() == QLatin1String("same-master-password") ? I18n::text(QStringLiteral("passwords.master_same_as_old")) : I18n::text(QStringLiteral("passwords.master_change_failed")).arg(vault_->lastError())); }); watcher->setFuture(QtConcurrent::run([vault = vault_, current, next] { return vault->changeMasterPassword(current, next); })); });
  connect(disable, &QPushButton::clicked, this, [this] { if (QMessageBox::question(this, I18n::text(QStringLiteral("toolbar.passwords")), I18n::text(QStringLiteral("passwords.disable_feature_confirm")), QMessageBox::Yes | QMessageBox::No, QMessageBox::No) == QMessageBox::Yes) { vault_->lock(); QSettings().setValue(QStringLiteral("browser/passwords/experimentalConsentAccepted"), false); refresh(); } });
  connect(backup, &QPushButton::clicked, this, &PasswordManagerPage::exportBackup); connect(restore, &QPushButton::clicked, this, &PasswordManagerPage::importBackup);
  connect(reset, &QPushButton::clicked, this, [this] { if (QMessageBox::warning(this, I18n::text(QStringLiteral("passwords.reset_vault")), I18n::text(QStringLiteral("passwords.reset_vault_confirm")), QMessageBox::Yes | QMessageBox::No, QMessageBox::No) == QMessageBox::Yes && !vault_->clearActiveVault()) QMessageBox::warning(this, I18n::text(QStringLiteral("toolbar.passwords")), vault_->lastError()); });
  connect(deleteVault, &QPushButton::clicked, this, [this] { const bool lastVault = vault_->vaults().size() == 1; const QString warning = lastVault ? I18n::text(QStringLiteral("passwords.delete_last_vault_confirm")) : I18n::text(QStringLiteral("passwords.delete_vault_confirm")); if (QMessageBox::warning(this, I18n::text(QStringLiteral("passwords.delete_vault")), warning, QMessageBox::Yes | QMessageBox::No, QMessageBox::No) == QMessageBox::Yes) { if (!vault_->deleteVault(vault_->activeVaultId())) QMessageBox::warning(this, I18n::text(QStringLiteral("toolbar.passwords")), vault_->lastError()); else if (lastVault) { QSettings().setValue(QStringLiteral("browser/passwords/experimentalConsentAccepted"), false); statusMessage_ = I18n::text(QStringLiteral("passwords.vault_deleted_reaccept")); refresh(); } } });
}
void PasswordManagerPage::createVault() {
  bool ok = false;
  const QString name = QInputDialog::getText(this, I18n::text(QStringLiteral("passwords.new_vault")), I18n::text(QStringLiteral("passwords.vault_name")), QLineEdit::Normal, {}, &ok).trimmed();
  if (!ok || name.isEmpty()) return;
  const QString master = QInputDialog::getText(this, I18n::text(QStringLiteral("passwords.new_vault")), I18n::text(QStringLiteral("passwords.master_password")), QLineEdit::Password, {}, &ok);
  if (!ok || master.isEmpty()) return;
  const QString confirmation = QInputDialog::getText(this, I18n::text(QStringLiteral("passwords.new_vault")), I18n::text(QStringLiteral("passwords.confirm_master")), QLineEdit::Password, {}, &ok);
  if (!ok || master != confirmation || !CredentialVaultManager::isStrongMasterPassword(master)) { QMessageBox::warning(this, I18n::text(QStringLiteral("passwords.new_vault")), I18n::text(QStringLiteral("passwords.master_rules_failed"))); return; }
  QString id;
  if (!vault_->createVault(name, master, &id)) { QMessageBox::warning(this, I18n::text(QStringLiteral("passwords.new_vault")), vault_->lastError()); return; }
  QString recoveryKey;
  if (vault_->createRecoveryKey(id, &recoveryKey)) showRecoveryKey(name, recoveryKey);
}

void PasswordManagerPage::showRecoveryKey(const QString &vaultName, QString recoveryKey) {
  QDialog dialog(this);
  dialog.setObjectName(QStringLiteral("vault-recovery-key-dialog"));
  dialog.setWindowTitle(I18n::text(QStringLiteral("passwords.recovery_key_title")));
  auto *layout = new QVBoxLayout(&dialog);
  auto *intro = new QLabel(I18n::text(QStringLiteral("passwords.recovery_key_intro")).arg(vaultName.toHtmlEscaped()), &dialog);
  intro->setWordWrap(true);
  intro->setTextFormat(Qt::RichText);
  layout->addWidget(intro);
  auto *keyField = new QLineEdit(recoveryKey, &dialog);
  keyField->setObjectName(QStringLiteral("vault-recovery-key"));
  keyField->setReadOnly(true);
  keyField->setAlignment(Qt::AlignCenter);
  QFont keyFont = QFontDatabase::systemFont(QFontDatabase::FixedFont);
  keyFont.setPixelSize(16);
  keyFont.setWeight(QFont::DemiBold);
  keyField->setFont(keyFont);
  keyField->setStyleSheet(QStringLiteral("padding:8px;"));
  keyField->setMinimumWidth(QFontMetrics(keyFont).horizontalAdvance(recoveryKey) + 80);
  layout->addWidget(keyField);
  auto *copy = new QPushButton(I18n::text(QStringLiteral("passwords.recovery_key_copy")), &dialog);
  copy->setObjectName(QStringLiteral("vault-recovery-key-copy"));
  layout->addWidget(copy, 0, Qt::AlignLeft);
  connect(copy, &QPushButton::clicked, &dialog, [keyField] {
    if (QClipboard *cb = QGuiApplication::clipboard()) {
      const QString value = keyField->text();
      cb->setText(value);
      // Like copied passwords: cleared after a short while if still there.
      QTimer::singleShot(60000, cb, [cb, value] { if (cb->text() == value) cb->clear(); });
    }
  });
  auto *saved = new QCheckBox(I18n::text(QStringLiteral("passwords.recovery_key_saved")), &dialog);
  saved->setObjectName(QStringLiteral("vault-recovery-key-saved"));
  layout->addWidget(saved);
  auto *buttons = new QDialogButtonBox(QDialogButtonBox::Ok, &dialog);
  buttons->button(QDialogButtonBox::Ok)->setEnabled(false);
  connect(saved, &QCheckBox::toggled, buttons->button(QDialogButtonBox::Ok), &QPushButton::setEnabled);
  connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
  layout->addWidget(buttons);
  // Closing without ticking the box is allowed (Esc); the key stays valid and
  // can be replaced from the menu.
  dialog.exec();
  keyField->clear();
  recoveryKey.fill(QChar());
}

void PasswordManagerPage::createRecoveryKeyForActiveVault() {
  const QString vaultId = vault_->activeVaultId();
  if (vaultId.isEmpty() || vault_->isVaultLocked(vaultId)) return;
  if (vault_->hasRecoveryKey(vaultId) &&
      QMessageBox::question(this, I18n::text(QStringLiteral("passwords.recovery_key_title")),
                            I18n::text(QStringLiteral("passwords.recovery_key_replace_confirm")),
                            QMessageBox::Yes | QMessageBox::No, QMessageBox::No) != QMessageBox::Yes) return;
  if (!ensureSensitiveAuthorization(vaultId)) return;
  QString name;
  for (const VaultMetadata &metadata : vault_->vaults()) if (metadata.id == vaultId) name = metadata.name;
  QString recoveryKey;
  if (!vault_->createRecoveryKey(vaultId, &recoveryKey)) {
    QMessageBox::warning(this, I18n::text(QStringLiteral("passwords.recovery_key_title")), vault_->lastError());
    return;
  }
  showRecoveryKey(name, recoveryKey);
  refresh();
}

void PasswordManagerPage::forgotMasterPassword(const QString &vaultId) {
  QString name;
  for (const VaultMetadata &metadata : vault_->vaults()) if (metadata.id == vaultId) name = metadata.name;
  if (name.isEmpty()) return;
  const auto deleteForgottenVault = [this, vaultId, name] {
    if (QMessageBox::warning(this, I18n::text(QStringLiteral("passwords.forgot_delete_title")),
                             I18n::text(QStringLiteral("passwords.forgot_delete_confirm")).arg(name),
                             QMessageBox::Yes | QMessageBox::No, QMessageBox::No) != QMessageBox::Yes) return;
    if (!vault_->deleteVault(vaultId)) {
      QMessageBox::warning(this, I18n::text(QStringLiteral("toolbar.passwords")), vault_->lastError());
      return;
    }
    statusMessage_ = I18n::text(QStringLiteral("passwords.forgot_vault_deleted")).arg(name);
    refresh();
  };
  if (!vault_->hasRecoveryKey(vaultId)) {
    QMessageBox box(QMessageBox::Information, I18n::text(QStringLiteral("passwords.forgot_title")),
                    I18n::text(QStringLiteral("passwords.forgot_no_recovery_key")).arg(name), QMessageBox::Cancel, this);
    auto *remove = box.addButton(I18n::text(QStringLiteral("passwords.forgot_delete_button")), QMessageBox::DestructiveRole);
    box.exec();
    if (box.clickedButton() == remove) deleteForgottenVault();
    return;
  }

  QDialog dialog(this);
  dialog.setObjectName(QStringLiteral("vault-forgot-dialog"));
  dialog.setWindowTitle(I18n::text(QStringLiteral("passwords.forgot_title")));
  auto *layout = new QVBoxLayout(&dialog);
  auto *intro = new QLabel(I18n::text(QStringLiteral("passwords.forgot_intro")).arg(name), &dialog);
  intro->setWordWrap(true);
  layout->addWidget(intro);
  auto *form = new QFormLayout;
  auto *key = new QLineEdit(&dialog);
  key->setObjectName(QStringLiteral("vault-forgot-recovery-key"));
  key->setPlaceholderText(QStringLiteral("XXXX-XXXX-XXXX-XXXX-XXXX-XXXX-XXXX-XXXX"));
  key->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
  key->setMaxLength(64);
  // Room for the whole XXXX-…-XXXX key (39 characters) plus padding.
  key->setMinimumWidth(QFontMetrics(key->font()).horizontalAdvance(QString(41, QLatin1Char('X'))) + 40);
  auto *next = passwordField(&dialog);
  next->setObjectName(QStringLiteral("vault-forgot-new-master"));
  auto *confirm = passwordField(&dialog);
  confirm->setObjectName(QStringLiteral("vault-forgot-confirm-master"));
  form->addRow(I18n::text(QStringLiteral("passwords.recovery_key_label")), key);
  form->addRow(I18n::text(QStringLiteral("passwords.new_master")), next);
  form->addRow(I18n::text(QStringLiteral("passwords.confirm_master")), confirm);
  layout->addLayout(form);
  auto *hint = new QLabel(&dialog);
  hint->setObjectName(QStringLiteral("vault-forgot-error"));
  hint->setWordWrap(true);
  hint->setStyleSheet(QStringLiteral("color:#ff7676;"));
  layout->addWidget(hint);
  auto *buttons = new QDialogButtonBox(QDialogButtonBox::Cancel, &dialog);
  auto *noKey = buttons->addButton(I18n::text(QStringLiteral("passwords.forgot_no_key_button")), QDialogButtonBox::DestructiveRole);
  noKey->setObjectName(QStringLiteral("vault-forgot-no-key"));
  auto *submit = buttons->addButton(I18n::text(QStringLiteral("passwords.forgot_reset_button")), QDialogButtonBox::AcceptRole);
  submit->setObjectName(QStringLiteral("vault-forgot-submit"));
  submit->setEnabled(false);
  buttons->button(QDialogButtonBox::Cancel)->setText(I18n::text(QStringLiteral("common.cancel")));
  layout->addWidget(buttons);
  const auto validate = [key, next, confirm, submit, hint] {
    const bool keyOk = !CredentialVault::normalizedRecoveryKey(key->text()).isEmpty();
    const bool strong = CredentialVaultManager::isStrongMasterPassword(next->text());
    const bool same = !next->text().isEmpty() && next->text() == confirm->text();
    hint->setText(!key->text().isEmpty() && !keyOk ? I18n::text(QStringLiteral("passwords.recovery_key_format"))
                  : !next->text().isEmpty() && !strong ? I18n::text(QStringLiteral("passwords.master_rules_failed"))
                  : !confirm->text().isEmpty() && !same ? I18n::text(QStringLiteral("passwords.passwords_mismatch"))
                  : QString{});
    submit->setEnabled(keyOk && strong && same);
  };
  connect(key, &QLineEdit::textChanged, &dialog, validate);
  connect(next, &QLineEdit::textChanged, &dialog, validate);
  connect(confirm, &QLineEdit::textChanged, &dialog, validate);
  bool wantsDelete = false;
  connect(noKey, &QPushButton::clicked, &dialog, [&dialog, &wantsDelete] { wantsDelete = true; dialog.reject(); });
  connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
  // The key derivation takes about a second: it runs on a worker while a
  // nested loop keeps the window painted. `reset` records the outcome, so a
  // close during the run cannot hide a master password that was changed.
  bool reset = false;
  connect(submit, &QPushButton::clicked, &dialog, [this, &dialog, &reset, vaultId, key, next, buttons, hint] {
    buttons->setEnabled(false);
    hint->setStyleSheet(QStringLiteral("color:#8fa1b5;"));
    hint->setText(I18n::text(QStringLiteral("passwords.changing_master")));
    QString recoveryKey = key->text();
    QString password = next->text();
    QFutureWatcher<bool> watcher;
    QEventLoop loop;
    connect(&watcher, &QFutureWatcher<bool>::finished, &loop, &QEventLoop::quit);
    watcher.setFuture(QtConcurrent::run([vault = vault_, vaultId, recoveryKey, password]() mutable {
      const bool ok = vault->resetMasterPasswordWithRecoveryKey(vaultId, recoveryKey, password);
      recoveryKey.fill(QChar());
      password.fill(QChar());
      return ok;
    }));
    recoveryKey.fill(QChar());
    password.fill(QChar());
    if (!watcher.isFinished()) loop.exec(QEventLoop::ExcludeUserInputEvents);
    if (watcher.result()) { reset = true; dialog.accept(); return; }
    hint->setStyleSheet(QStringLiteral("color:#ff7676;"));
    const QString error = vault_->lastError();
    hint->setText(error == QLatin1String("invalid-recovery-key") ? I18n::text(QStringLiteral("passwords.recovery_key_wrong"))
                  : error == QLatin1String("same-master-password") ? I18n::text(QStringLiteral("passwords.master_same_as_old"))
                  : error == QLatin1String("unlock-rate-limited")
                      ? I18n::text(QStringLiteral("passwords.recovery_rate_limited")).arg(vault_->remainingVaultUnlockCooldownSeconds(vaultId))
                      : I18n::text(QStringLiteral("passwords.master_change_failed")).arg(error));
    buttons->setEnabled(true);
  });
  dialog.exec();
  key->clear(); next->clear(); confirm->clear();
  if (reset) {
    vault_->setActiveVault(vaultId);
    statusMessage_ = I18n::text(QStringLiteral("passwords.forgot_master_reset"));
    refresh();
  } else if (wantsDelete) {
    deleteForgottenVault();
  }
}
void PasswordManagerPage::exportBackup() {
  if (privateBrowsing_ || !vault_->exists() || vault_->isLocked()) return;
  for (const VaultMetadata &metadata : vault_->vaults()) {
    if (!ensureSensitiveAuthorization(metadata.id)) return;
  }
  QString path = QFileDialog::getSaveFileName(this, I18n::text(QStringLiteral("passwords.backup_vaults_title")), QStandardPaths::writableLocation(QStandardPaths::DocumentsLocation) + QStringLiteral("/dalinira-kasalar.dalinira-vault-backup"), I18n::text(QStringLiteral("passwords.backup_filter")));
  if (path.isEmpty()) return;
  if (!path.endsWith(QStringLiteral(".dalinira-vault-backup"), Qt::CaseInsensitive)) path += QStringLiteral(".dalinira-vault-backup");
  bool ok = false; const QString password = QInputDialog::getText(this, I18n::text(QStringLiteral("passwords.backup_password")), I18n::text(QStringLiteral("passwords.backup_password_prompt")), QLineEdit::Password, {}, &ok); if (!ok || password.isEmpty()) return;
  const QString confirmation = QInputDialog::getText(this, I18n::text(QStringLiteral("passwords.backup_password")), I18n::text(QStringLiteral("passwords.confirm_backup_password")), QLineEdit::Password, {}, &ok); if (!ok || password != confirmation || !CredentialVaultManager::isStrongMasterPassword(password)) { QMessageBox::warning(this, I18n::text(QStringLiteral("passwords.backup")), I18n::text(QStringLiteral("passwords.backup_password_rules_failed"))); return; }
  if (!vault_->exportAuthorizedBackup(path, password)) {
    const QString error = vault_->lastError();
    QMessageBox::warning(this, I18n::text(QStringLiteral("passwords.backup")),
                         error == QLatin1String("backup-authorization-expired")
                             ? I18n::text(QStringLiteral("passwords.backup_authorization_expired")) : error);
  } else {
    status_->setText(I18n::text(QStringLiteral("passwords.backup_created")).arg(path));
  }
}
bool PasswordManagerPage::canImportBackup() const {
  if (privateBrowsing_ || creatingVault_) return false;
  if (vault_->exists()) return !vault_->isLocked();
  return vault_->vaults().isEmpty() &&
         QSettings().value(QStringLiteral("browser/passwords/experimentalConsentAccepted"), false).toBool();
}

void PasswordManagerPage::importBackup() {
  if (!canImportBackup()) return;
  const QString path = QFileDialog::getOpenFileName(this, I18n::text(QStringLiteral("passwords.import_backup_title")), QStandardPaths::writableLocation(QStandardPaths::DocumentsLocation), I18n::text(QStringLiteral("passwords.backup_filter"))); if (path.isEmpty()) return;
  bool ok = false; const QString password = QInputDialog::getText(this, I18n::text(QStringLiteral("passwords.import_backup")), I18n::text(QStringLiteral("passwords.backup_password")), QLineEdit::Password, {}, &ok); if (!ok || password.isEmpty()) return;
  if (!canImportBackup()) return;
  QStringList imported;
  if (!vault_->importBackup(path, password, &imported)) {
    QMessageBox::warning(this, I18n::text(QStringLiteral("passwords.import_backup")), vault_->lastError());
  } else {
    statusMessage_ = I18n::text(QStringLiteral("passwords.imported_vaults")).arg(imported.join(QStringLiteral(", ")));
    status_->setText(statusMessage_);
  }
}
void PasswordManagerPage::addCredential(const QString &id) {
  if (vault_->isLocked()) return;
  if (!id.isEmpty() && !ensureSensitiveAuthorization(vault_->owningVaultId(id))) return;
  QDialog dialog(this); dialog.setWindowTitle(id.isEmpty() ? I18n::text(QStringLiteral("passwords.add_credential")) : I18n::text(QStringLiteral("passwords.edit_credential"))); auto *form = new QFormLayout(&dialog); auto *origin = new QLineEdit(&dialog); auto *username = new QLineEdit(&dialog); auto *password = passwordField(&dialog); if (!id.isEmpty()) { CredentialSecret value; if (!vault_->reveal(id, &value)) return; origin->setText(value.origin); origin->setReadOnly(true); username->setText(value.username); password->setText(value.password); QTimer::singleShot(15000, password, &QLineEdit::clear); }
  auto *generator = new QWidget(&dialog); auto *generatorLayout = new QHBoxLayout(generator); generatorLayout->setContentsMargins(0, 0, 0, 0); auto *length = new QSpinBox(generator); length->setRange(8, 128); length->setValue(20); auto *upper = new QCheckBox(QStringLiteral("A-Z"), generator); auto *lower = new QCheckBox(QStringLiteral("a-z"), generator); auto *digits = new QCheckBox(QStringLiteral("0-9"), generator); auto *symbols = new QCheckBox(I18n::text(QStringLiteral("passwords.symbols")), generator); upper->setChecked(true); lower->setChecked(true); digits->setChecked(true); symbols->setChecked(true); auto *generate = new QPushButton(I18n::text(QStringLiteral("passwords.generate")), generator); generatorLayout->addWidget(length); generatorLayout->addWidget(upper); generatorLayout->addWidget(lower); generatorLayout->addWidget(digits); generatorLayout->addWidget(symbols); generatorLayout->addWidget(generate);
  form->addRow(I18n::text(QStringLiteral("passwords.https_origin")), origin); form->addRow(I18n::text(QStringLiteral("passwords.username")), username); form->addRow(I18n::text(QStringLiteral("passwords.password")), password); form->addRow(I18n::text(QStringLiteral("passwords.secure_generator")), generator); auto *buttons = new QDialogButtonBox(QDialogButtonBox::Save | QDialogButtonBox::Cancel, &dialog); form->addRow(buttons); connect(generate, &QPushButton::clicked, &dialog, [password, length, upper, lower, digits, symbols] { password->setText(generatedPassword(length->value(), upper->isChecked(), lower->isChecked(), digits->isChecked(), symbols->isChecked())); }); connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept); connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject); if (dialog.exec() != QDialog::Accepted) return; bool update = false; const CredentialSecret candidate{origin->text(), username->text(), password->text(), {}}; const bool saved = id.isEmpty() ? vault_->save(candidate, &update) : vault_->update(id, candidate); password->clear(); if (!saved) QMessageBox::warning(this, I18n::text(QStringLiteral("toolbar.passwords")), I18n::text(QStringLiteral("passwords.save_failed")).arg(vault_->lastError()));
}
void PasswordManagerPage::copyPassword(const QString &id) {
  if (!ensureSensitiveAuthorization(vault_->owningVaultId(id))) return;
  CredentialSecret secret;
  if (!vault_->reveal(id, &secret)) return;
  QClipboard *clipboard = QGuiApplication::clipboard();
  clipboard->setText(secret.password);
  const QString copiedValue = secret.password;
  secret.wipe();
  QTimer::singleShot(30000, qApp, [copiedValue] {
    QClipboard *cb = QGuiApplication::clipboard();
    if (cb && cb->text() == copiedValue) {
      cb->clear();
    }
  });
}

bool PasswordManagerPage::ensureSensitiveAuthorization(const QString &vaultId) {
  if (vaultId.isEmpty()) return false;
  if (vault_->hasSensitiveAuthorization(vaultId)) return true;
  QString vaultName;
  for (const VaultMetadata &metadata : vault_->vaults()) {
    if (metadata.id == vaultId) { vaultName = metadata.name; break; }
  }
  bool ok = false;
  QString master = QInputDialog::getText(
      this, I18n::text(QStringLiteral("passwords.reauthenticate_title")),
      I18n::text(QStringLiteral("passwords.reauthenticate_prompt")).arg(vaultName),
      QLineEdit::Password, {}, &ok);
  if (!ok || master.isEmpty()) { master.fill(QChar()); return false; }
  const bool authorized = vault_->authorizeSensitiveAction(vaultId, master);
  master.fill(QChar());
  if (!authorized) {
    QMessageBox::warning(this, I18n::text(QStringLiteral("passwords.reauthenticate_title")),
                         I18n::text(QStringLiteral("passwords.reauthenticate_failed")));
  }
  return authorized;
}
