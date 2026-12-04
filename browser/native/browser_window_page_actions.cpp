#include "browser_window.h"
#include "engine/x11_top_level_geometry.h"
#include "layout/browser_layout_controller.h"
#include "browser_window_internal.h"
#include "core/browser_icons.h"
#include "core/browser_profile_service.h"
#include "desktop_tabs/tab_strip_widget.h"
#include "desktop_tabs/find_bar_widget.h"
#include "engine/engine_view.h"
#include "i18n/i18n.h"
#include "passwords/credential_vault.h"
#include "passwords/credential_vault_manager.h"
#include "passwords/vault_unlock_dialog.h"

#include <algorithm>

#include <QAction>
#include <QDir>
#include <QFileDialog>
#include <QInputDialog>
#include <QMessageBox>
#include <QPrintDialog>
#include <QPointer>
#include <QPrinter>
#include <QPushButton>
#include <QRegularExpression>
#include <QScopeGuard>
#include <QSettings>
#include <QTextBrowser>
#include <QToolBar>
#include <QVBoxLayout>

using dalinira::i18n::I18n;

void BrowserWindow::showFindBar() {
  if (!findBar_) {
    findBar_ = new dalinira::desktop_tabs::FindBarWidget(this);
    connect(findBar_, &dalinira::desktop_tabs::FindBarWidget::findRequested,
            this, &BrowserWindow::handleFindRequest);
    connect(findBar_, &dalinira::desktop_tabs::FindBarWidget::clearFindRequested,
            this, &BrowserWindow::handleClearFind);
    connect(findBar_, &dalinira::desktop_tabs::FindBarWidget::closeRequested,
            this, &BrowserWindow::hideFindBar);
  }
  const bool reopening = findBar_->isHidden();
  findBar_->refreshAppearance();
  keepOverlayAboveNativePage(findBar_);
  updateFindBarPosition();
  findBar_->show();
  findBar_->raise();

  const auto usableSelection = [](const QString &text) {
    const QString trimmed = text.trimmed();
    return trimmed.contains(QLatin1Char('\n')) ? QString() : trimmed;
  };
  if (reopening && !findBar_->findText().isEmpty()) {
    // Closing cleared the highlights; the kept query searches again.
    handleFindRequest(findBar_->findText(), true, findBar_->isCaseSensitive());
  }
  findBar_->focusAndSelectAll();

  // The page's selection prefills once the page answers (there is no
  // synchronous selection), unless the user has started typing meanwhile.
  auto *engineView = currentEngineView();
  if (engineView) {
    const QPointer<dalinira::desktop_tabs::FindBarWidget> bar = findBar_;
    const QString queryAtOpen = findBar_->findText();
    const QPointer<dalinira::engine::EngineView> source = engineView;
    const QPointer<BrowserWindow> owner = this;
    engineView->requestSelectedText(
        [owner, bar, source, queryAtOpen, usableSelection](const QVariant &value) {
          const QString text = usableSelection(value.toString());
          if (!owner || !source || owner->currentEngineView() != source || !bar || !bar->isVisible() ||
              text.isEmpty() || bar->findText() != queryAtOpen ||
              text == queryAtOpen)
            return;
          bar->setFindText(text);
          bar->focusAndSelectAll();
        });
  }
}

void BrowserWindow::hideFindBar() {
  if (findBar_) {
    findBar_->hide();
  }
  handleClearFind();
  if (auto *engineView = currentEngineView()) {
    engineView->setFocus(Qt::ShortcutFocusReason);
  }
}

void BrowserWindow::updateFindBarPosition() {
  if (!findBar_) return;
  constexpr int horizontalMargin = 12;
  constexpr int verticalGap = 7;
  const int availableWidth = std::max(220, width() - horizontalMargin * 2);
  const int popupWidth = std::min(findBar_->sizeHint().width(), availableWidth);
  const int popupHeight = findBar_->sizeHint().height();
  const int navBottom = navigationInSidePanel() && findButton_ && findButton_->isVisible()
      ? findButton_->mapTo(this, QPoint(0, findButton_->height())).y()
      : navBar_ ? navBar_->mapTo(this, QPoint(0, navBar_->height())).y() : 80;
  const int top = std::min(std::max(0, height() - popupHeight), navBottom + verticalGap);
  // Hang under the toolbar's find button like the other toolbar popups, but
  // never past the window edge (narrow windows, button hidden in fullscreen).
  int rightEdge = width() - horizontalMargin;
  if (findButton_ && findButton_->isVisible()) {
    rightEdge = std::min(rightEdge, findButton_->mapTo(this, QPoint(findButton_->width(), 0)).x());
  }
  const int left = std::clamp(rightEdge - popupWidth, horizontalMargin,
                              std::max(horizontalMargin, width() - horizontalMargin - popupWidth));
  findBar_->setGeometry(left, top, popupWidth, popupHeight);
}

void BrowserWindow::handleFindRequest(const QString &text, bool forward, bool caseSensitive) {
  if (auto *ev = currentEngineView()) {
    if (text.isEmpty()) {
      handleClearFind();
      return;
    }
    ev->findText(text, forward, caseSensitive);
  }
}

void BrowserWindow::handleClearFind() {
  if (auto *ev = currentEngineView()) {
    ev->clearFind();
  }
  if (findBar_) {
    findBar_->clearMatchCount();
  }
}

void BrowserWindow::fillCurrentPageFromVault() {
  if (isIncognito() || !currentEngineSupports(dalinira::engine::EngineCapability::PasswordAutofill)) return;
  if (!services_.profileService || !services_.profileService->isPasswordAutofillEnabled()) return;
  auto *vault = services_.profileService->credentialVault();
  if (!vault) return;
  const int tabIndex = tabStrip_ ? tabStrip_->currentIndex() : -1;
  if (tabIndex < 0 || tabIndex >= tabs_.size()) return;
  auto *view = currentEngineView();
  if (!view || tabs_.at(tabIndex).engineView != view || tabs_.at(tabIndex).isInternal ||
      view->isPrivateBrowsing() || view->isLoading()) {
    return;
  }
  const QUrl pageUrl = tabActionUrl(tabIndex);
  const QString origin = CredentialVaultManager::canonicalHttpsOrigin(pageUrl);
  const QString expectedDocId = view->documentId();
  if (origin.isEmpty() || expectedDocId.isEmpty() ||
      CredentialVaultManager::canonicalHttpsOrigin(view->url()) != origin) {
    return;
  }
  const uint64_t expectedTabId = tabs_.at(tabIndex).id;
  const QPointer<dalinira::engine::EngineView> guardedView(view);
  const auto stillSameActiveDocument = [this, guardedView, expectedTabId, expectedDocId, origin]() -> bool {
    if (isIncognito() || !guardedView || currentEngineView() != guardedView) return false;
    const int currentIdx = tabStrip_ ? tabStrip_->currentIndex() : -1;
    if (currentIdx < 0 || currentIdx >= tabs_.size()) return false;
    const auto &tab = tabs_.at(currentIdx);
    if (tab.id != expectedTabId || tab.engineView != guardedView || tab.isInternal) return false;
    if (guardedView->isPrivateBrowsing() || guardedView->isLoading()) return false;
    if (guardedView->documentId() != expectedDocId) return false;
    return CredentialVaultManager::canonicalHttpsOrigin(tabActionUrl(currentIdx)) == origin &&
           CredentialVaultManager::canonicalHttpsOrigin(guardedView->url()) == origin;
  };

  // Only vaults that hold (or, while locked, hint at) a login for this site:
  // a site without a saved login never prompts to unlock.
  const QVector<VaultMetadata> vaults = vault->vaultsForOrigin(pageUrl);
  if (vaults.isEmpty()) return;
  // Numbered entries keep duplicate labels apart; the choice is resolved by
  // position, never by matching the label text.
  const auto chooseIndex = [this](const QString &title, const QStringList &labels) -> int {
    QStringList items;
    for (int i = 0; i < labels.size(); ++i) items.append(QStringLiteral("%1. %2").arg(i + 1).arg(labels.at(i)));
    bool ok = false;
    const QString selected = QInputDialog::getItem(this, title, title, items, 0, false, &ok);
    return ok ? items.indexOf(selected) : -1;
  };
  int vaultIndex = 0;
  if (vaults.size() > 1) {
    QStringList names;
    for (const VaultMetadata &metadata : vaults) names.append(metadata.name);
    vaultIndex = chooseIndex(I18n::text(QStringLiteral("passwords.choose_vault")), names);
    if (vaultIndex < 0 || vaultIndex >= vaults.size() || !stillSameActiveDocument()) return;
  }
  const QString vaultId = vaults.at(vaultIndex).id;
  // Within the re-authentication window (the vault's auto-lock time) an
  // unlocked vault fills without asking again.
  if (vault->isVaultLocked(vaultId) || !vault->hasSensitiveAuthorization(vaultId)) {
    VaultUnlockDialog unlock(vault, origin, this, VaultUnlockDialog::Purpose::ReauthenticateForAutofill, vaultId);
    if (unlock.exec() != QDialog::Accepted || !stillSameActiveDocument() ||
        !vault->hasSensitiveAuthorization(vaultId)) {
      return;
    }
  }

  QVector<CredentialMetadata> records;
  for (const CredentialMetadata &record : vault->forOrigin(pageUrl)) {
    if (record.vaultId == vaultId && record.origin == origin) records.append(record);
  }
  if (records.isEmpty()) return;
  int recordIndex = 0;
  if (records.size() > 1) {
    // Never list full identities: masked, numbered, selected by position.
    QStringList identities;
    for (const CredentialMetadata &record : records) identities.append(CredentialVaultManager::maskIdentity(record.username));
    recordIndex = chooseIndex(I18n::text(QStringLiteral("passwords.choose_account")), identities);
    if (recordIndex < 0 || recordIndex >= records.size() || !stillSameActiveDocument()) return;
  }

  if (!stillSameActiveDocument() || !vault->hasSensitiveAuthorization(vaultId)) return;
  CredentialSecret secret;
  const auto wipeSecret = qScopeGuard([&secret] { secret.wipe(); });
  if (!vault->reveal(records.at(recordIndex).id, &secret)) return;
  if (CredentialVault::canonicalHttpsOrigin(QUrl(secret.origin)) != origin ||
      secret.username.isEmpty() || secret.password.isEmpty() || !stillSameActiveDocument()) {
    return;
  }
  guardedView->fillLoginForm(expectedDocId, origin, secret.username, secret.password, [origin](bool ok) {
    if (!ok) qWarning() << "LangPassword autofill failed for" << origin;
  });
  secret.wipe();
}

void BrowserWindow::fillCurrentPageFromVaultRecord(const QString &recordId) {
  if (recordId.isEmpty() || isIncognito() || isActiveTabTor() ||
      !currentEngineSupports(dalinira::engine::EngineCapability::PasswordAutofill)) {
    return;
  }
  if (!services_.profileService || !services_.profileService->isPasswordAutofillEnabled()) return;
  auto *vault = services_.profileService->credentialVault();
  if (!vault || !vault->exists()) return;
  const int tabIndex = tabStrip_ ? tabStrip_->currentIndex() : -1;
  if (tabIndex < 0 || tabIndex >= tabs_.size()) return;
  auto *view = currentEngineView();
  if (!view || tabs_.at(tabIndex).engineView != view || tabs_.at(tabIndex).isInternal ||
      tabs_.at(tabIndex).isTor || view->isPrivateBrowsing() || view->isLoading()) {
    return;
  }
  const QUrl pageUrl = tabActionUrl(tabIndex);
  const QString origin = CredentialVaultManager::canonicalHttpsOrigin(pageUrl);
  const QString expectedDocId = view->documentId();
  if (origin.isEmpty() || expectedDocId.isEmpty() ||
      CredentialVaultManager::canonicalHttpsOrigin(view->url()) != origin) {
    return;
  }
  const uint64_t expectedTabId = tabs_.at(tabIndex).id;
  const QPointer<dalinira::engine::EngineView> guardedView(view);
  const auto stillSameActiveDocument = [this, guardedView, expectedTabId, expectedDocId, origin]() -> bool {
    if (isIncognito() || !guardedView || currentEngineView() != guardedView) return false;
    const int currentIdx = tabStrip_ ? tabStrip_->currentIndex() : -1;
    if (currentIdx < 0 || currentIdx >= tabs_.size()) return false;
    const auto &tab = tabs_.at(currentIdx);
    if (tab.id != expectedTabId || tab.engineView != guardedView || tab.isInternal || tab.isTor) return false;
    if (guardedView->isPrivateBrowsing() || guardedView->isLoading()) return false;
    if (guardedView->documentId() != expectedDocId) return false;
    return CredentialVaultManager::canonicalHttpsOrigin(tabActionUrl(currentIdx)) == origin &&
           CredentialVaultManager::canonicalHttpsOrigin(guardedView->url()) == origin;
  };

  const QString vaultId = vault->owningVaultId(recordId);
  if (vaultId.isEmpty()) return;
  if (vault->isVaultLocked(vaultId) || !vault->hasSensitiveAuthorization(vaultId)) {
    VaultUnlockDialog unlock(vault, origin, this, VaultUnlockDialog::Purpose::ReauthenticateForAutofill, vaultId);
    if (unlock.exec() != QDialog::Accepted || !stillSameActiveDocument() ||
        !vault->hasSensitiveAuthorization(vaultId)) {
      return;
    }
  }
  if (!stillSameActiveDocument()) return;
  CredentialSecret secret;
  const auto wipeSecret = qScopeGuard([&secret] { secret.wipe(); });
  if (!vault->reveal(recordId, &secret)) return;
  if (CredentialVault::canonicalHttpsOrigin(QUrl(secret.origin)) != origin ||
      secret.username.isEmpty() || secret.password.isEmpty() || !stillSameActiveDocument()) {
    return;
  }
  guardedView->fillLoginForm(expectedDocId, origin, secret.username, secret.password, [origin](bool ok) {
    if (!ok) qWarning() << "LangPassword autofill failed for" << origin;
  });
  secret.wipe();
}

void BrowserWindow::printCurrentPage() {
  // Also reached by shortcut: an engine without printing has nothing to show.
  if (!currentEngineSupports(dalinira::engine::EngineCapability::Print)) return;
  if (auto *ev = currentEngineView()) {
    if (ev->hasOwnPrintDialog()) {
      ev->print();
      return;
    }
    const QPointer<dalinira::engine::EngineView> target(ev);
    QPrinter printer(QPrinter::HighResolution);
    QPrintDialog dialog(&printer, this);
    dialog.setWindowTitle(I18n::text(QStringLiteral("print.dialog_title")));
    if (dialog.exec() != QDialog::Accepted || !target) return;
    // Qt's "Print to File" writes a PDF; any other choice is a real printer.
    if (printer.outputFormat() == QPrinter::PdfFormat || printer.printerName().isEmpty()) {
      if (!printer.outputFileName().isEmpty()) target->printToPdf(printer.outputFileName());
    } else {
      target->printToPrinter(printer.printerName(), printer.copyCount());
    }
  }
}

void BrowserWindow::printCurrentPageToPdf() {
  // No save dialog for a PDF the engine would never write.
  if (!currentEngineSupports(dalinira::engine::EngineCapability::PrintToPdf)) return;
  if (auto *ev = currentEngineView()) {
    QString title = ev->title().trimmed();
    if (title.isEmpty()) title = I18n::text(QStringLiteral("page.default_file_name"));
    title.replace(QRegularExpression(QStringLiteral("[/\\\\?%*:|\"<>]")), QStringLiteral("_"));
    const QString defaultPath = QDir::homePath() + QLatin1Char('/') + title + QStringLiteral(".pdf");
    const QString filePath = QFileDialog::getSaveFileName(this,
        I18n::text(QStringLiteral("print.pdf_save_title")),
        defaultPath,
        I18n::text(QStringLiteral("print.pdf_filter")));
    if (!filePath.isEmpty()) {
      ev->printToPdf(filePath);
    }
  }
}

void BrowserWindow::captureVisiblePage() {
  if (isActiveTabTor()) return;
  auto *ev = currentEngineView();
  if (!ev) return;
  QString title = ev->title().trimmed();
  if (title.isEmpty()) title = I18n::text(QStringLiteral("page.default_file_name"));
  title.replace(QRegularExpression(QStringLiteral("[/\\\\?%*:|\"<>]")), QStringLiteral("_"));
  const QString filePath = QFileDialog::getSaveFileName(
      this,
      I18n::text(QStringLiteral("capture.save_title")),
      QDir::homePath() + QLatin1Char('/') + title + QStringLiteral(".png"),
      I18n::text(QStringLiteral("capture.png_filter")));
  if (filePath.isEmpty()) return;
  QString target = filePath;
  if (!target.endsWith(QStringLiteral(".png"), Qt::CaseInsensitive)) target += QStringLiteral(".png");
  const QPointer<BrowserWindow> guard(this);
  const auto save = [guard, target](const QImage &capture) {
    if (!guard) return;
    if (capture.isNull() || !capture.save(target, "PNG")) {
      QMessageBox::warning(guard,
          I18n::text(QStringLiteral("capture.error_title")),
          I18n::text(QStringLiteral("capture.error")));
    }
  };
  ev->requestSnapshot(save);
}

void BrowserWindow::showReaderMode() {
  if (isActiveTabTor()) return;
  auto *sourceEv = currentEngineView();
  const int sourceIndex = tabStrip_ ? tabStrip_->currentIndex() : -1;
  if (!sourceEv || sourceIndex < 0 || sourceIndex >= tabs_.size()) return;
  const QUrl sourceUrl = sourceEv->url();
  if (sourceUrl.scheme() != QLatin1String("http") && sourceUrl.scheme() != QLatin1String("https")) return;
  const uint64_t sourceTabId = tabs_[sourceIndex].id;
  const QPointer<BrowserWindow> guard(this);
  auto callback = [guard, sourceTabId](const QVariant &value) {
    if (!guard) return;
    const QVariantMap article = value.toMap();
    const QVariantList blocks = article.value(QStringLiteral("blocks")).toList();
    if (blocks.isEmpty()) {
      QMessageBox::information(guard,
          I18n::text(QStringLiteral("reader.title")),
          I18n::text(QStringLiteral("reader.unsupported")));
      return;
    }

    auto *readerPage = new QWidget;
    readerPage->setObjectName(QStringLiteral("reader-mode-page"));
    auto *layout = new QVBoxLayout(readerPage);
    layout->setContentsMargins(56, 28, 56, 28);
    layout->setSpacing(14);
    auto *exit = new QPushButton(I18n::text(QStringLiteral("reader.exit")), readerPage);
    exit->setObjectName(QStringLiteral("reader-exit-button"));
    exit->setMaximumWidth(220);
    layout->addWidget(exit, 0, Qt::AlignLeft);
    auto *content = new QTextBrowser(readerPage);
    content->setObjectName(QStringLiteral("reader-content"));
    content->setOpenExternalLinks(true);
    content->setStyleSheet(QStringLiteral("QTextBrowser{background:#f7f3e8;color:#24211d;border:0;padding:24px;font:18px serif;}"));
    QString html = QStringLiteral("<h1>%1</h1><p><small>%2</small></p>")
        .arg(article.value(QStringLiteral("title")).toString().toHtmlEscaped(),
             article.value(QStringLiteral("site")).toString().toHtmlEscaped());
    for (const QVariant &itemValue : blocks) {
      const QVariantMap item = itemValue.toMap();
      const QString tag = item.value(QStringLiteral("tag")).toString();
      const QString text = item.value(QStringLiteral("text")).toString().left(12000).toHtmlEscaped();
      if (tag.startsWith(QLatin1Char('h'))) html += QStringLiteral("<h2>%1</h2>").arg(text);
      else if (tag == QLatin1String("blockquote")) html += QStringLiteral("<blockquote>%1</blockquote>").arg(text);
      else html += QStringLiteral("<p>%1</p>").arg(text);
    }
    content->setHtml(html);
    layout->addWidget(content, 1);
    const int readerIndex = guard->addInternalTab(readerPage,
        article.value(QStringLiteral("title")).toString().left(80),
        BrowserIcons::icon(BrowserIcon::Cards), QStringLiteral("reader-mode"));
    if (readerIndex < 0) { readerPage->deleteLater(); return; }
    const uint64_t readerTabId = guard->tabs_[readerIndex].id;
    QObject::connect(exit, &QPushButton::clicked, guard, [guard, sourceTabId, readerTabId] {
      if (!guard) return;
      const int reader = guard->findIndexByTabId(readerTabId);
      if (reader >= 0) guard->closeTab(reader);
      const int source = guard->findIndexByTabId(sourceTabId);
      if (source >= 0) guard->switchTab(source);
    });
  };

  sourceEv->requestReaderArticle(callback);
}

void BrowserWindow::toggleBrowserFullScreen() {
  if (isFullScreen()) {
    isWebFullScreen_ = false;
    if (topBar_) topBar_->show();
    if (navBar_) navBar_->setVisible(!navigationInSidePanel());
    if (layoutController_) layoutController_->setFullScreen(false);
    showNormal();
    if (windowStateBeforeFullScreen_.testFlag(Qt::WindowMaximized)) showMaximized();
    else if (!geometryBeforeFullScreen_.isNull()) dalinira::engine::setTopLevelGeometry(this, geometryBeforeFullScreen_);
    updateBookmarkBarVisibility();
    return;
  }
  windowStateBeforeFullScreen_ = windowState();
  geometryBeforeFullScreen_ = geometry();
  isWebFullScreen_ = true;
  if (topBar_) topBar_->hide();
  if (navBar_) navBar_->hide();
  applyBookmarkBarPresentation();  // isWebFullScreen_: hidden, no floating reveal
  // Fullscreen is never covered: a side panel stays collapsed, no edge reveal.
  if (layoutController_) layoutController_->setFullScreen(true);
  showFullScreen();
}

void BrowserWindow::setPageFullScreen(bool on, QWidget *owner) {
  pageFullScreenOwner_ = on ? owner : nullptr;
  if (on) {
    if (!isWebFullScreen_) {
      windowStateBeforeFullScreen_ = windowState();
      geometryBeforeFullScreen_ = geometry();
      isWebFullScreen_ = true;
      if (topBar_) topBar_->hide();
      if (navBar_) navBar_->hide();
      applyBookmarkBarPresentation();
      if (layoutController_) layoutController_->setFullScreen(true);
      showFullScreen();
    }
  } else {
    if (isWebFullScreen_) {
      isWebFullScreen_ = false;
      if (topBar_) topBar_->show();
      if (navBar_) navBar_->setVisible(!navigationInSidePanel());
      if (layoutController_) layoutController_->setFullScreen(false);
      updateBookmarkBarVisibility();
      const Qt::WindowStates prevState = windowStateBeforeFullScreen_ & ~Qt::WindowFullScreen;
      if (prevState.testFlag(Qt::WindowMaximized)) {
        showMaximized();
      } else {
        showNormal();
        if (!geometryBeforeFullScreen_.isNull()) {
          dalinira::engine::setTopLevelGeometry(this, geometryBeforeFullScreen_);
        }
      }
    }
  }
}
