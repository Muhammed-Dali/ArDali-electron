#include "webapp/web_app_panel_host.h"

#include "i18n/i18n.h"
#include "i18n/widget_i18n.h"

#include <QEvent>
#include <QHBoxLayout>
#include <QKeyEvent>
#include <QLabel>
#include <QStackedWidget>
#include <QToolButton>
#include <QVBoxLayout>

using dalinira::i18n::I18n;

namespace dalinira::webapp {

WebAppPanelHost::WebAppPanelHost(QWidget *host, QWidget *area) : QWidget(host), host_(host), area_(area) {
  setObjectName(QStringLiteral("webAppPanelHost"));
  setAttribute(Qt::WA_StyledBackground, true);
  setAutoFillBackground(true);
  setFocusPolicy(Qt::StrongFocus);

  auto *layout = new QVBoxLayout(this);
  layout->setContentsMargins(0, 0, 0, 0);
  layout->setSpacing(0);

  auto *header = new QWidget(this);
  header->setObjectName(QStringLiteral("webAppPanelHeader"));
  header->setAttribute(Qt::WA_StyledBackground, true);
  auto *headerLayout = new QHBoxLayout(header);
  headerLayout->setContentsMargins(8, 6, 12, 6);
  headerLayout->setSpacing(8);
  backButton_ = new QToolButton(header);
  backButton_->setObjectName(QStringLiteral("webAppPanelBack"));
  backButton_->setAutoRaise(true);
  backButton_->setFixedSize(32, 32);
  backButton_->setIconSize(QSize(18, 18));
  backButton_->setText(QString::fromUtf8("←"));
  connect(backButton_, &QToolButton::clicked, this, [this] { back(); });
  title_ = new QLabel(header);
  title_->setObjectName(QStringLiteral("webAppPanelTitle"));
  title_->setProperty(dalinira::i18n::kSkipRetranslationProperty, true);
  headerLayout->addWidget(backButton_);
  headerLayout->addWidget(title_, 1);
  layout->addWidget(header);

  pages_ = new QStackedWidget(this);
  pages_->setObjectName(QStringLiteral("webAppPanelPages"));
  layout->addWidget(pages_, 1);

  if (area_) area_->installEventFilter(this);
  if (host_) host_->installEventFilter(this);
  connect(&dalinira::i18n::LanguageManager::instance(), &dalinira::i18n::LanguageManager::languageChanged, this,
          &WebAppPanelHost::retranslate);
  hide();
}

void WebAppPanelHost::setBackIcon(const QIcon &icon) {
  backButton_->setIcon(icon);
  backButton_->setText(icon.isNull() ? QString::fromUtf8("←") : QString());
}

void WebAppPanelHost::setBackToolTip(const QString &toolTip) {
  backButton_->setToolTip(toolTip);
  backButton_->setAccessibleName(toolTip);
}

void WebAppPanelHost::setOverlayHook(std::function<void(QWidget *)> hook) { overlayHook_ = std::move(hook); }

QWidget *WebAppPanelHost::currentPage() const { return stack_.isEmpty() ? nullptr : stack_.last().page.data(); }

bool WebAppPanelHost::contains(QWidget *page) const { return page && pages_->indexOf(page) >= 0; }

void WebAppPanelHost::push(QWidget *page, const QString &titleKey) {
  if (!page) return;
  const bool wasOpen = isOpen();
  if (pages_->indexOf(page) < 0) pages_->addWidget(page);
  // Already on the stack: back to it (the pages above it are left).
  for (int i = 0; i < stack_.size(); ++i) {
    if (stack_.at(i).page == page) {
      stack_.resize(i + 1);
      stack_[i].titleKey = titleKey;
      showCurrent();
      if (!wasOpen) emit openedChanged(true);
      return;
    }
  }
  stack_.push_back({page, titleKey});
  showCurrent();
  if (!wasOpen) emit openedChanged(true);
}

bool WebAppPanelHost::back() {
  if (stack_.isEmpty()) return false;
  stack_.removeLast();
  // Pages deleted meanwhile drop out.
  while (!stack_.isEmpty() && !stack_.last().page) stack_.removeLast();
  if (stack_.isEmpty()) {
    hide();
    emit currentPageChanged(nullptr);
    emit openedChanged(false);
    return true;
  }
  showCurrent();
  return true;
}

void WebAppPanelHost::closePanel() {
  if (stack_.isEmpty()) return;
  stack_.clear();
  hide();
  emit currentPageChanged(nullptr);
  emit openedChanged(false);
}

void WebAppPanelHost::showCurrent() {
  QWidget *page = currentPage();
  if (!page) return;
  pages_->setCurrentWidget(page);
  retranslate();
  relayout();
  show();
  if (overlayHook_) overlayHook_(this);
  else raise();
  page->setFocus(Qt::OtherFocusReason);
  emit currentPageChanged(page);
}

void WebAppPanelHost::retranslate() {
  title_->setText(stack_.isEmpty() ? QString() : I18n::text(stack_.last().titleKey));
}

void WebAppPanelHost::relayout() {
  if (!host_ || !area_) return;
  setGeometry(QRect(area_->mapTo(host_, QPoint(0, 0)), area_->size()));
}

bool WebAppPanelHost::eventFilter(QObject *watched, QEvent *event) {
  if ((watched == area_ || watched == host_) &&
      (event->type() == QEvent::Resize || event->type() == QEvent::Move || event->type() == QEvent::Show))
    relayout();
  return QWidget::eventFilter(watched, event);
}

void WebAppPanelHost::keyPressEvent(QKeyEvent *event) {
  if (event->key() == Qt::Key_Escape) {
    closePanel();
    event->accept();
    return;
  }
  QWidget::keyPressEvent(event);
}

}  // namespace dalinira::webapp
