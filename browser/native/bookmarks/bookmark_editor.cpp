#include "bookmark_editor.h"
#include "bookmark_visuals.h"
#include "core/browser_profile_service.h"
#include "i18n/i18n.h"
#include <QComboBox>
#include <QCoreApplication>
#include <QDialog>
#include <QDialogButtonBox>
#include <QFormLayout>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QInputDialog>
#include <QLabel>
#include <QLineEdit>
#include <QPalette>
#include <QPushButton>
#include <QVBoxLayout>
using dalinira::i18n::I18n;
namespace { QString t(const char *key) { return I18n::text(QString::fromLatin1(key)); } }

BookmarkEditor::BookmarkEditor(BrowserProfileService *profile, QWidget *parent) : QWidget(parent), profile_(profile) {
  setObjectName(QStringLiteral("bookmarkEditor"));
  auto *layout = new QVBoxLayout(this);
  auto *form = new QFormLayout;
  form->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);
  name_ = new QLineEdit(this); name_->setObjectName(QStringLiteral("bookmarkName"));
  url_ = new QLineEdit(this); url_->setObjectName(QStringLiteral("bookmarkUrl"));
  tags_ = new QLineEdit(this); tags_->setObjectName(QStringLiteral("bookmarkTags"));
  folder_ = new QComboBox(this); folder_->setObjectName(QStringLiteral("bookmarkFolder"));
  folder_->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
  form->addRow(t("library.name"), name_); form->addRow(t("library.url"), url_);
  form->addRow(t("library.location"), folder_); form->addRow(t("library.tags"), tags_);
  layout->addLayout(form);
  error_ = new QLabel(this); error_->setObjectName(QStringLiteral("bookmarkError")); error_->setWordWrap(true);
  layout->addWidget(error_);
  auto *actions = new QHBoxLayout;
  auto *folder = new QPushButton(t("library.new_folder"), this); folder->setObjectName(QStringLiteral("bookmarkNewFolder"));
  auto *save = new QPushButton(t("library.save"), this); save->setObjectName(QStringLiteral("bookmarkSave")); save->setDefault(true);
  remove_ = new QPushButton(t("library.remove"), this); remove_->setObjectName(QStringLiteral("bookmarkRemove"));
  BookmarkVisuals::button(folder, BrowserIcon::Folder);
  BookmarkVisuals::button(save, BrowserIcon::Save);
  BookmarkVisuals::button(remove_, BrowserIcon::Trash);
  folder_->setIconSize(QSize(16, 16));
  actions->addWidget(folder); actions->addStretch(); actions->addWidget(remove_); actions->addWidget(save);
  layout->addLayout(actions);
  connect(save, &QPushButton::clicked, this, [this] { this->save(); });
  connect(remove_, &QPushButton::clicked, this, [this] { if (profile_->removeBookmark(original_)) emit removed(); });
  connect(folder, &QPushButton::clicked, this, [this] {
    bool ok = false;
    const auto name = QInputDialog::getText(this, t("library.new_folder"), t("library.name"), QLineEdit::Normal, {}, &ok).trimmed();
    if (!ok || name.isEmpty()) return;
    if (name.contains('/')) { error_->setText(t("library.invalid_folder")); return; }
    const auto path = folder_->currentData().toString() + '/' + name;
    if (!profile_->createBookmarkFolder(path)) { error_->setText(t("library.invalid_folder")); return; }
    refreshFolders(); folder_->setCurrentIndex(folder_->findData(path));
  });
  refreshFolders();
}
void BookmarkEditor::refreshFolders() {
  const auto selected = folder_->currentData(); folder_->clear();
  for (const auto &folder : profile_->bookmarkFolders()) folder_->addItem(BookmarkVisuals::folderIcon(folder), BrowserProfileService::bookmarkFolderLabel(folder), folder);
  int index = folder_->findData(selected);
  if (index < 0) index = folder_->findData(QStringLiteral("toolbar"));
  folder_->setCurrentIndex(index);
}
void BookmarkEditor::setBookmark(const QUrl &url, const QString &title, const QString &folder) {
  original_ = QUrl{}; name_->setText(title); url_->setText(url.toString()); tags_->clear(); error_->clear();
  refreshFolders(); folder_->setCurrentIndex(folder_->findData(folder));
  for (const auto &item : profile_->bookmarkItems()) {
    if (item.url != url) continue;
    original_ = item.url; name_->setText(item.title); url_->setText(item.url.toString());
    tags_->setText(item.tags.join(QStringLiteral(", "))); folder_->setCurrentIndex(folder_->findData(item.folder)); break;
  }
  remove_->setVisible(!original_.isEmpty());
}
bool BookmarkEditor::save() {
  if (!profile_->updateBookmark(original_, QUrl::fromUserInput(url_->text()), name_->text(),
                                 folder_->currentData().toString(), tags_->text().split(','))) {
    error_->setText(t("library.invalid_bookmark")); return false;
  }
  original_ = QUrl::fromUserInput(url_->text()); error_->clear(); emit saved(original_); return true;
}
QDialog *openBookmarkEditor(BrowserProfileService *profile, const QUrl &url, const QString &title,
                            const QString &folder, QWidget *parent) {
  auto *dialog = new QDialog(parent);
  dialog->setObjectName(QStringLiteral("bookmarkEditorDialog")); dialog->setAttribute(Qt::WA_DeleteOnClose);
  const bool light = qobject_cast<QGuiApplication *>(QCoreApplication::instance()) &&
                     QGuiApplication::palette().color(QPalette::Window).lightness() >= 128;
  if (light) {
    dialog->setStyleSheet(QStringLiteral("QDialog{background:#f7f9fc;color:#17212b;} QLabel{color:#17212b;} QLineEdit,QComboBox{background:#ffffff;color:#17212b;border:1px solid #c7d1dc;border-radius:5px;padding:6px;} QPushButton{background:#e8eef5;color:#243343;border:1px solid #c2ceda;border-radius:6px;padding:6px 10px;} QPushButton:hover{background:#dce6f0;}"));
  } else {
    dialog->setStyleSheet(QStringLiteral("QDialog{background:#1c1b22;color:#e8eef5;} QLabel{color:#e8eef5;} QLineEdit,QComboBox{background:#242832;color:#e8eef5;border:1px solid #424553;border-radius:5px;padding:6px;} QPushButton{background:#2b303c;color:#e8eef5;border:1px solid #515566;border-radius:6px;padding:6px 10px;} QPushButton:hover{background:#354860;}"));
  }
  dialog->setWindowTitle(t("library.edit_bookmark")); dialog->resize(500, 280); dialog->setMinimumWidth(360);
  auto *layout = new QVBoxLayout(dialog);
  auto *editor = new BookmarkEditor(profile, dialog); editor->setBookmark(url, title, folder); layout->addWidget(editor);
  auto *buttons = new QDialogButtonBox(QDialogButtonBox::Cancel, dialog); layout->addWidget(buttons);
  QObject::connect(buttons, &QDialogButtonBox::rejected, dialog, &QDialog::reject);
  QObject::connect(editor, &BookmarkEditor::saved, dialog, &QDialog::accept);
  QObject::connect(editor, &BookmarkEditor::removed, dialog, &QDialog::accept);
  dialog->open(); return dialog;
}
