#include "themedmessagedialog.h"
#include <QVBoxLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QEvent>
#include <QApplication>

// MainWindow 是不显示的宿主窗口，HudWindow 才是界面窗口。
// 若弹窗以不可见的 MainWindow 为父窗口，会显示在 HudWindow 后面，操作人员看不到。
static QWidget* resolveDialogParent(QWidget* parent)
{
    if (parent && parent->isVisible()) return parent;
    if (QWidget* active = QApplication::activeWindow()) {
        if (active->isVisible()) return active;
    }
    return parent;
}

static const char* kStyle =
    "QDialog {"
    "  background:#020806; border:1px solid #00cc88; border-radius:4px; }"
    "QLabel#titleLabel {"
    "  color:#00cc88; font-family:'Microsoft YaHei UI'; font-size:12px;"
    "  padding:4px 8px; border-bottom:1px solid #00cc88; background:#07110e; }"
    "QLabel#msgLabel {"
    "  color:#9aa0a6; font-family:'Microsoft YaHei UI'; font-size:12px; padding:4px; }"
    "QPushButton {"
    "  background:transparent; color:#00cc88; border:1px solid #00cc88;"
    "  border-radius:2px; padding:4px 20px;"
    "  font-family:'Microsoft YaHei UI'; font-size:12px; }"
    "QPushButton:hover { background:#0d2a1e; color:#00ff99; border-color:#00ff99; }";

ThemedMessageDialog::ThemedMessageDialog(QWidget* parent,
                                         const QString& title,
                                         const QString& message,
                                         bool withCancel)
    : QDialog(parent, Qt::FramelessWindowHint | Qt::Dialog)
{
    // 重要提示必须显示在最上层（尤其是操作窗口 HudWindow 之上）
    setWindowFlag(Qt::WindowStaysOnTopHint, true);
    setStyleSheet(kStyle);
    setFixedWidth(380);

    auto* root = new QVBoxLayout(this);
    root->setContentsMargins(0, 0, 0, 0);
    root->setSpacing(0);

    auto* titleLabel = new QLabel(title, this);
    titleLabel->setObjectName("titleLabel");
    root->addWidget(titleLabel);

    auto* body = new QVBoxLayout;
    body->setContentsMargins(16, 14, 16, 14);
    body->setSpacing(14);

    auto* msgLabel = new QLabel(message, this);
    msgLabel->setObjectName("msgLabel");
    msgLabel->setWordWrap(true);
    body->addWidget(msgLabel);

    auto* btnRow = new QHBoxLayout;
    btnRow->addStretch();
    if (withCancel) {
        cancelBtn_ = new QPushButton(tr("取消"), this);
        connect(cancelBtn_, &QPushButton::clicked, this, &QDialog::reject);
        btnRow->addWidget(cancelBtn_);
    }
    okBtn_ = new QPushButton(tr("确定"), this);
    connect(okBtn_, &QPushButton::clicked, this, &QDialog::accept);
    btnRow->addWidget(okBtn_);
    body->addLayout(btnRow);

    root->addLayout(body);
}

void ThemedMessageDialog::changeEvent(QEvent* e)
{
    if (e->type() == QEvent::LanguageChange) {
        okBtn_->setText(tr("确定"));
        if (cancelBtn_) cancelBtn_->setText(tr("取消"));
    }
    QDialog::changeEvent(e);
}

void ThemedMessageDialog::warning(QWidget* parent, const QString& title, const QString& msg)
{
    ThemedMessageDialog dlg(resolveDialogParent(parent), title, msg);
    dlg.raise();
    dlg.activateWindow();
    dlg.exec();
}

void ThemedMessageDialog::information(QWidget* parent, const QString& title, const QString& msg)
{
    ThemedMessageDialog dlg(resolveDialogParent(parent), title, msg);
    dlg.raise();
    dlg.activateWindow();
    dlg.exec();
}

bool ThemedMessageDialog::question(QWidget* parent, const QString& title, const QString& msg)
{
    ThemedMessageDialog dlg(resolveDialogParent(parent), title, msg, true);
    dlg.raise();
    dlg.activateWindow();
    return dlg.exec() == QDialog::Accepted;
}

ThemedMessageDialog* ThemedMessageDialog::openNonModal(QWidget* parent,
                                                        const QString& title,
                                                        const QString& msg)
{
    auto* dlg = new ThemedMessageDialog(resolveDialogParent(parent), title, msg);
    dlg->setAttribute(Qt::WA_DeleteOnClose);
    dlg->show();
    dlg->raise();
    dlg->activateWindow();
    return dlg;
}
