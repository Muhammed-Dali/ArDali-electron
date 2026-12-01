#include "side_panel_quick_access_widget.h"
#include "i18n/i18n.h"
#include "i18n/language_manager.h"
#include <QLabel>
#include <QMenu>
#include <QToolButton>
#include <QVBoxLayout>
#include <QSet>
#include <QScrollArea>

namespace dalinira::layout {
SidePanelQuickAccessWidget::SidePanelQuickAccessWidget(QWidget *parent) : QWidget(parent) {
  setObjectName(QStringLiteral("sidePanelQuickAccess"));
  auto *layout = new QVBoxLayout(this);
  layout->setContentsMargins(0, 2, 0, 4);
  layout->setSpacing(3);
  heading_ = new QLabel(this);
  heading_->setContentsMargins(4, 4, 4, 2);
  layout->addWidget(heading_);
  scroll_ = new QScrollArea(this);
  scroll_->setWidgetResizable(true);
  scroll_->setFrameShape(QFrame::NoFrame);
  scroll_->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
  auto *content = new QWidget(scroll_);
  content->setObjectName(QStringLiteral("sidePanelQuickAccessRows"));
  rows_ = new QVBoxLayout(content);
  rows_->setAlignment(Qt::AlignTop);
  rows_->setSpacing(2);
  rows_->setContentsMargins(0, 0, 0, 0);
  scroll_->setWidget(content);
  layout->addWidget(scroll_);
  const auto translate = [this] {
    heading_->setText(dalinira::i18n::I18n::text(QStringLiteral("sidepanel.quick_access")));
    setAccessibleName(heading_->text());
  };
  connect(&dalinira::i18n::LanguageManager::instance(), &dalinira::i18n::LanguageManager::languageChanged, this, translate);
  translate();
  setStyleSheet(QStringLiteral(
      "QScrollArea, QWidget#sidePanelQuickAccessRows { background:transparent; }"
      "QToolButton#sidePanelQuickAccessButton { text-align:left; padding:4px 7px; border:1px solid transparent;"
      "border-radius:6px; background:transparent; color:palette(window-text); }"
      "QToolButton#sidePanelQuickAccessButton:hover { background:rgba(125,155,185,0.15); }"
      "QToolButton#sidePanelQuickAccessButton:checked { background:rgba(80,150,200,0.22); border-color:rgba(90,160,210,0.3); }"));
  hide();
}

void SidePanelQuickAccessWidget::setItems(const QVector<SidePanelQuickAccessItem> &items) {
  QSet<QUrl> kept;
  for (const auto &item : items) kept.insert(item.url);
  for (auto it = buttons_.begin(); it != buttons_.end();) {
    if (kept.contains(it.key())) { ++it; continue; }
    auto *button = it.value();
    rows_->removeWidget(button);
    button->hide();
    button->deleteLater();
    it = buttons_.erase(it);
  }
  for (int index = 0; index < items.size(); ++index) {
    const auto &item = items[index];
    auto *button = buttons_.value(item.url);
    if (!button) {
      button = new QToolButton(scroll_->widget());
      button->setObjectName(QStringLiteral("sidePanelQuickAccessButton"));
      button->setProperty("dalinira_i18n_skip", true);
      button->setProperty("quickAccessUrl", item.url);
      button->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
      button->setCheckable(true);
      button->setFixedHeight(32);
      button->setMinimumWidth(0);
      button->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
      button->setIconSize(QSize(16, 16));
      button->setCursor(Qt::PointingHandCursor);
      button->setContextMenuPolicy(Qt::CustomContextMenu);
      connect(button, &QToolButton::clicked, this, [this, url = item.url] { emit activated(url); });
      connect(button, &QWidget::customContextMenuRequested, this, [this, button, url = item.url](const QPoint &pos) {
        QMenu menu(button);
        auto *remove = menu.addAction(dalinira::i18n::I18n::text(QStringLiteral("bookmark.remove_shortcut")).arg(button->text()));
        if (menu.exec(button->mapToGlobal(pos)) == remove) emit removeRequested(url);
      });
      buttons_.insert(item.url, button);
    }
    rows_->insertWidget(index, button);
    button->setText(item.title.isEmpty() ? item.url.host() : item.title);
    button->setAccessibleName(button->text());
    button->setToolTip(item.url.toDisplayString());
    button->setIcon(item.icon);
    button->setChecked(item.active);
    button->setProperty("quickAccessLoaded", item.loaded);
    button->show();
  }
  scroll_->setFixedHeight(qMin(static_cast<int>(items.size()), 6) * 34 + 2);
  setVisible(!items.isEmpty());
}
}  // namespace dalinira::layout
