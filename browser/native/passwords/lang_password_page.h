#pragma once

#include "password_manager_page.h"

#include <functional>

class BrowserProfileService;
class QLabel;
class QListWidget;

class LangPasswordPage final : public QWidget {
  Q_OBJECT

 public:
  enum class Section { Vault, Autofill, PasswordSecurity, Management };

  explicit LangPasswordPage(BrowserProfileService *profile, QWidget *parent = nullptr);
  void selectSection(Section section);
  void refreshAppearance();
  PasswordManagerPage *vaultPage() const { return vaultPage_; }

 private:
  void retranslateUi();

  BrowserProfileService *profile_ = nullptr;
  QListWidget *navigation_ = nullptr;
  PasswordManagerPage *vaultPage_ = nullptr;
  QLabel *subtitle_ = nullptr;
  std::function<void()> syncState_;
  std::function<void()> retranslateSections_;
};
