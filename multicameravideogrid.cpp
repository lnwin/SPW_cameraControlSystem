#include "multicameravideogrid.h"
#include "udpserver.h"
#include <QPainter>
#include <QMouseEvent>
#include <QPushButton>
#include <QVBoxLayout>
#include <QInputDialog>
#include <QCoreApplication>
#include <QMenu>
#include <QAction>

// ==================== ClickableLabel ====================

void ClickableLabel::mouseDoubleClickEvent(QMouseEvent* event)
{
    qDebug() << "[ClickableLabel] mouseDoubleClickEvent triggered!";
    emit doubleClicked();
    QLabel::mouseDoubleClickEvent(event);
}

// ==================== VideoWindowWidget ====================

#include <QWindow>
#include <functional>

namespace {
// 标题栏按钮：风格同主界面（绿色线条图标，悬停高亮，关闭按钮悬停变红）
class DetachedTitleButton : public QWidget
{
public:
    enum Kind { Min, Max, Close };
    DetachedTitleButton(Kind k, QWidget* parent) : QWidget(parent), kind_(k)
    {
        setFixedSize(32, 32);
        setAttribute(Qt::WA_Hover, true);
    }
    std::function<void()> onClick;

protected:
    void enterEvent(QEvent*) override { hover_ = true; update(); }
    void leaveEvent(QEvent*) override { hover_ = false; pressed_ = false; update(); }
    // 必须接受按下事件：否则事件冒泡到标题栏触发 startSystemMove，系统移动循环会吞掉释放事件，按钮点击失效
    void mousePressEvent(QMouseEvent* e) override
    {
        if (e->button() == Qt::LeftButton) pressed_ = true;
        e->accept();
    }
    void mouseReleaseEvent(QMouseEvent* e) override
    {
        const bool fire = pressed_ && e->button() == Qt::LeftButton && rect().contains(e->pos());
        pressed_ = false;
        e->accept();
        if (fire && onClick) onClick();
    }
    void paintEvent(QPaintEvent*) override
    {
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing);
        const bool isClose = (kind_ == Close);
        const QColor ic = hover_ ? (isClose ? QColor("#ff3040") : QColor("#00ff99")) : QColor("#00cc88");
        if (hover_) {
            p.setPen(ic);
            p.setBrush(isClose ? QColor("#3a0808") : QColor("#0d2a1e"));
            p.drawRoundedRect(QRectF(0.5, 0.5, width() - 1, height() - 1), 2, 2);
        }
        p.setBrush(Qt::NoBrush);
        p.setPen(QPen(ic, isClose ? 2.0 : 1.5));
        const QPointF o((width() - 14) / 2.0, (height() - 14) / 2.0);
        if (kind_ == Min) {
            p.drawLine(o + QPointF(1, 10), o + QPointF(13, 10));
        } else if (kind_ == Max) {
            p.drawRect(QRectF(o.x() + 1, o.y() + 1, 12, 12));
        } else {
            p.drawLine(o + QPointF(2, 2), o + QPointF(12, 12));
            p.drawLine(o + QPointF(12, 2), o + QPointF(2, 12));
        }
    }

private:
    Kind kind_;
    bool hover_ = false;
    bool pressed_ = false;
};

// 标题栏：高 32，底色 #020806，绿色边框与文字，可拖动，双击最大化/还原
class DetachedTitleBar : public QWidget
{
public:
    explicit DetachedTitleBar(QWidget* parent) : QWidget(parent)
    {
        setFixedHeight(32);
        auto* bMin = new DetachedTitleButton(DetachedTitleButton::Min, this);
        auto* bMax = new DetachedTitleButton(DetachedTitleButton::Max, this);
        auto* bClose = new DetachedTitleButton(DetachedTitleButton::Close, this);
        bMin->onClick = [this]() { window()->showMinimized(); };
        bMax->onClick = [this]() { toggleMax(); };
        bClose->onClick = [this]() { window()->close(); };
        btns_[0] = bMin; btns_[1] = bMax; btns_[2] = bClose;
    }
    void setTitle(const QString& t) { title_ = t; update(); }

protected:
    void resizeEvent(QResizeEvent*) override
    {
        btns_[2]->move(width() - 32, 0);
        btns_[1]->move(width() - 64, 0);
        btns_[0]->move(width() - 96, 0);
    }
    void mousePressEvent(QMouseEvent* e) override
    {
        if (e->button() == Qt::LeftButton && window()->windowHandle() && !window()->isMaximized())
            window()->windowHandle()->startSystemMove();
    }
    void mouseDoubleClickEvent(QMouseEvent* e) override
    {
        if (e->button() == Qt::LeftButton) toggleMax();
    }
    void paintEvent(QPaintEvent*) override
    {
        QPainter p(this);
        p.fillRect(rect(), QColor("#020806"));
        p.setPen(QColor("#00cc88"));
        p.drawRect(rect().adjusted(0, 0, -1, -1));
        QFont f("Microsoft YaHei UI");
        f.setPixelSize(12);
        p.setFont(f);
        p.drawText(QRect(10, 0, width() - 110, height()), Qt::AlignVCenter | Qt::AlignLeft, title_);
    }

private:
    void toggleMax()
    {
        QWidget* w = window();
        if (w->isMaximized()) w->showNormal(); else w->showMaximized();
    }
    QString title_;
    DetachedTitleButton* btns_[3] = {nullptr, nullptr, nullptr};
};

// 独立显示窗口：无边框 + 自绘标题栏（风格同主界面），视图铺满，滚轮缩放由 ZoomPanImageView 提供
class DetachedCameraWindow : public QWidget
{
public:
    explicit DetachedCameraWindow(QWidget* parent)
        : QWidget(parent, Qt::Window | Qt::FramelessWindowHint)
    {
        setMouseTracking(true);
        setMinimumSize(320, 200);
        bar_ = new DetachedTitleBar(this);
        // 标题栏显式使用普通箭头；否则会继承窗口边缘热区残留的缩放/拖动光标
        bar_->setCursor(Qt::ArrowCursor);
        view_ = new ZoomPanImageView(this);
        // 鼠标从边缘热区进入标题栏/视频区时，窗口收不到移动事件，需在 Enter 时清除残留光标
        bar_->installEventFilter(this);
        view_->installEventFilter(this);
        view_->setZoomRange(1.0, 5.0);
        // 独立窗口与主 UI 使用相同的显示裁剪：左右各裁 290（1920 -> 1340 宽），不裁上下（仅影响显示，不影响录像/截图）
        view_->setDisplayCrop(290, 290);
        connect(this, &QWidget::windowTitleChanged, this, [this](const QString& t) { bar_->setTitle(t); });
    }
    ZoomPanImageView* view() const { return view_; }

protected:
    // Esc 关闭独立窗口
    void keyPressEvent(QKeyEvent* e) override
    {
        if (e->key() == Qt::Key_Escape) {
            close();
            return;
        }
        QWidget::keyPressEvent(e);
    }

    void resizeEvent(QResizeEvent* e) override
    {
        QWidget::resizeEvent(e);
        const int m = isMaximized() ? 0 : kEdge;
        bar_->setGeometry(m, m, width() - 2 * m, 32);
        view_->setGeometry(m, m + 32, width() - 2 * m, height() - 2 * m - 32);
    }

    void paintEvent(QPaintEvent*) override
    {
        QPainter p(this);
        p.fillRect(rect(), QColor("#020806"));
        p.setPen(QColor("#00cc88"));
        p.drawRect(rect().adjusted(0, 0, -1, -1));
    }

    // 无边框窗口的边缘/四角缩放（交给系统处理）
    void mouseMoveEvent(QMouseEvent* e) override
    {
        const Qt::Edges ed = edgesAt(e->pos());
        if (ed == (Qt::LeftEdge | Qt::TopEdge) || ed == (Qt::RightEdge | Qt::BottomEdge)) setCursor(Qt::SizeFDiagCursor);
        else if (ed == (Qt::RightEdge | Qt::TopEdge) || ed == (Qt::LeftEdge | Qt::BottomEdge)) setCursor(Qt::SizeBDiagCursor);
        else if (ed & (Qt::LeftEdge | Qt::RightEdge)) setCursor(Qt::SizeHorCursor);
        else if (ed & (Qt::TopEdge | Qt::BottomEdge)) setCursor(Qt::SizeVerCursor);
        else unsetCursor();
        QWidget::mouseMoveEvent(e);
    }
    void mousePressEvent(QMouseEvent* e) override
    {
        if (e->button() == Qt::LeftButton && windowHandle()) {
            const Qt::Edges ed = edgesAt(e->pos());
            if (ed) { windowHandle()->startSystemResize(ed); return; }
        }
        QWidget::mousePressEvent(e);
    }
    void leaveEvent(QEvent* e) override { unsetCursor(); QWidget::leaveEvent(e); }

    bool eventFilter(QObject* obj, QEvent* e) override
    {
        if ((obj == bar_ || obj == view_) && e->type() == QEvent::Enter) unsetCursor();
        return QWidget::eventFilter(obj, e);
    }

private:
    static constexpr int kEdge = 5;
    Qt::Edges edgesAt(const QPoint& pos) const
    {
        Qt::Edges ed;
        if (isMaximized()) return ed;
        if (pos.x() < kEdge) ed |= Qt::LeftEdge;
        if (pos.x() >= width() - kEdge) ed |= Qt::RightEdge;
        if (pos.y() < kEdge) ed |= Qt::TopEdge;
        if (pos.y() >= height() - kEdge) ed |= Qt::BottomEdge;
        return ed;
    }
    DetachedTitleBar* bar_ = nullptr;
    ZoomPanImageView* view_ = nullptr;
};
} // namespace

VideoWindowWidget::VideoWindowWidget(CameraView* cameraView, QWidget* parent)
    : QWidget(parent)
    , cameraView_(cameraView)
{
    setMinimumSize(160, 120);

    // 设置默认叠加文字
    overlayText_ = tr("双击改动文字信息");

    // 启用 CameraView 的 overlay 功能，并设置默认叠加文字
    cameraView_->setOverlayEnabled(true);
    cameraView_->setOverlayText(overlayText_);

    // 为视频视图安装事件过滤器，捕获双击事件
    ZoomPanImageView* videoView = cameraView_->view();
    if (videoView) {
        videoView->installEventFilter(this);
        qDebug() << "[VideoWidget] Event filter installed on ZoomPanImageView for" << cameraView_->sn();
    }

    // 不创建 infoLabel_ - CameraView 内部的 applyOverlayInto() 会绘制叠加信息
    // 不创建 fullscreenBtn_ - HudWindow级别已有全屏按钮

    // 选中提示条：绿色背景 + 橙色文字，默认隐藏，鼠标事件穿透不影响点击/拖动
    // 挂在视频视图上，浮在画面之上（左下角），大小只包住文字
    QWidget* tipParent = videoView ? static_cast<QWidget*>(videoView) : static_cast<QWidget*>(this);
    selectedTip_ = new QLabel(tr("当前选中相机"), tipParent);
    selectedTip_->setAttribute(Qt::WA_TransparentForMouseEvents, true);
    selectedTip_->setStyleSheet(
        "QLabel { background-color: #0a8f4e; color: #ff9800;"
        " font-size: 12px; font-weight: bold; padding: 2px 8px; }");
    selectedTip_->adjustSize();
    selectedTip_->hide();
}

void VideoWindowWidget::updateInfo()
{
    // 不再需要更新 infoLabel_，CameraView 内部会绘制叠加信息
}

void VideoWindowWidget::raiseSelectedTip()
{
    layoutSelectedTip();
}

void VideoWindowWidget::layoutSelectedTip()
{
    if (!selectedTip_) return;
    QWidget* p = selectedTip_->parentWidget();
    if (!p) return;
    selectedTip_->adjustSize();
    // 左下角，留 6px 边距
    selectedTip_->move(6, p->height() - selectedTip_->height() - 6);
    if (selected_) selectedTip_->raise();
}

void VideoWindowWidget::openDetachedWindow()
{
    if (!cameraView_) return;

    // 已有独立窗口则直接置前，避免重复创建
    if (detachedWin_) {
        detachedWin_->show();
        detachedWin_->raise();
        detachedWin_->activateWindow();
        return;
    }

    auto* win = new DetachedCameraWindow(window());
    win->setAttribute(Qt::WA_DeleteOnClose, true);
    win->setWindowTitle(tr("相机 %1").arg(cameraView_->sn()));
    win->resize(960, 540);

    // 相机移除时一并关闭独立窗口。
    // 不能连 CameraView::destroyed：~CameraView 开头会 disconnect(this, nullptr...) 断开全部连接。
    // 改连本窗口包装器的 destroyed：removeCameraWindow 必然 deleteLater 它，连接不会被断开。
    connect(this, &QObject::destroyed, win, &QWidget::close);

    cameraView_->addExtraView(win->view());
    // 独立窗口关闭销毁时立即清理 extraViews_ 空项（QPointer 在 destroyed 发出前已置空）。
    // 以 cameraView_ 为上下文对象，相机销毁时连接自动断开；QPointer 防止相机已不存在。
    QPointer<CameraView> cv(cameraView_);
    connect(win->view(), &QObject::destroyed, cameraView_, [cv]() {
        if (cv) cv->purgeExtraViews();
    });
    detachedWin_ = win;
    win->show();
}

void VideoWindowWidget::setSelected(bool selected)
{
    if (selected_ == selected) {
        return;
    }
    selected_ = selected;

    // 选中时在画面下方显示提示条，取消选中时隐藏
    if (selectedTip_) {
        if (selected_) {
            selectedTip_->show();
            layoutSelectedTip();
        } else {
            selectedTip_->hide();
        }
    }
    update();
}

void VideoWindowWidget::mousePressEvent(QMouseEvent* event)
{
    qDebug() << "[VideoWidget] mousePressEvent: button=" << event->button() << "pos=" << event->pos();
    if (event->button() == Qt::LeftButton) {
        emit clicked(sn());
    }

    // 将事件转发给父控件（MultiCameraVideoGrid），让它可以处理窗口拖动
    if (parentWidget()) {
        QMouseEvent parentEvent(event->type(), mapToParent(event->pos()), event->globalPos(),
                               event->button(), event->buttons(), event->modifiers());
        QCoreApplication::sendEvent(parentWidget(), &parentEvent);
        if (parentEvent.isAccepted()) {
            event->accept();
            return;
        }
    }

    QWidget::mousePressEvent(event);
}

void VideoWindowWidget::mouseDoubleClickEvent(QMouseEvent* event)
{
    qDebug() << "[VideoWidget] mouseDoubleClickEvent triggered! button=" << event->button();
    if (event->button() == Qt::LeftButton) {
        qDebug() << "[VideoWidget] Double-click on left button, current overlayText:" << overlayText_;

        // 双击编辑叠加文字
        bool ok;
        QString newText = QInputDialog::getText(this, tr("编辑顶部文字"),
                                                 tr("顶部叠加文字："),
                                                 QLineEdit::Normal,
                                                 overlayText_, &ok);
        qDebug() << "[VideoWidget] Dialog returned: ok=" << ok << "newText=" << newText;

        if (ok) {
            qDebug() << "[VideoWidget] Calling setOverlayText with:" << newText;
            setOverlayText(newText);
        }
        event->accept();
        return;
    }
    QWidget::mouseDoubleClickEvent(event);
}

void VideoWindowWidget::setOverlayText(const QString& text)
{
    qDebug() << "[VideoWidget] setOverlayText called: old=" << overlayText_ << "new=" << text;
    overlayText_ = text;

    // 用户修改了文字，标记为非默认文字
    isDefaultOverlayText_ = false;

    // 更新 CameraView 的叠加文字
    if (cameraView_) {
        cameraView_->setOverlayText(overlayText_);
    }

    qDebug() << "[VideoWidget] overlayText updated and sent to CameraView";
}

bool VideoWindowWidget::eventFilter(QObject* obj, QEvent* event)
{
    // 处理 ZoomPanImageView 上的鼠标事件
    if (obj == cameraView_->view()) {
        // 视频视图尺寸变化时，提示条跟随贴回左下角
        if (event->type() == QEvent::Resize) {
            layoutSelectedTip();
        }
        // 右键：弹出菜单，可创建该相机的独立显示窗口
        if (event->type() == QEvent::MouseButtonPress) {
            QMouseEvent* me = static_cast<QMouseEvent*>(event);
            if (me->button() == Qt::RightButton) {
                // 菜单不设父对象：exec 期间相机可能被移除导致本控件销毁，栈对象+父对象会重复释放
                QPointer<VideoWindowWidget> guard(this);
                QMenu menu;
                // 菜单风格同主界面：深色底、绿色文字、悬停高亮
                menu.setStyleSheet(
                    "QMenu { background-color: #020806; border: 1px solid #00cc88; padding: 2px; }"
                    "QMenu::item { color: #00cc88; padding: 6px 24px; background: transparent; }"
                    "QMenu::item:selected { background-color: #0d2a1e; color: #00ff99; }");
                QAction* actDetach = menu.addAction(tr("创建单独显示窗口"));
                QAction* chosen = menu.exec(me->globalPos());
                if (guard && chosen == actDetach) {
                    openDetachedWindow();
                }
                return true;
            }
        }
        // 双击事件用于编辑文字
        if (event->type() == QEvent::MouseButtonDblClick) {
            QMouseEvent* mouseEvent = static_cast<QMouseEvent*>(event);
            qDebug() << "[VideoWidget] eventFilter caught MouseButtonDblClick on ZoomPanImageView, button=" << mouseEvent->button();

            if (mouseEvent->button() == Qt::LeftButton) {
                qDebug() << "[VideoWidget] Left button double-click detected, current overlayText:" << overlayText_;

                // 创建自定义样式的输入对话框
                QDialog dlg(this);
                dlg.setWindowFlags(Qt::FramelessWindowHint | Qt::Dialog);  // 无边框
                dlg.setModal(true);
                dlg.setFixedSize(400, 180);

                // 设置主对话框背景
                dlg.setStyleSheet("QDialog { background-color: #1e1e1e; }");

                // 创建布局
                QVBoxLayout* mainLayout = new QVBoxLayout(&dlg);
                mainLayout->setContentsMargins(0, 0, 0, 0);
                mainLayout->setSpacing(0);

                // 自定义标题栏
                QWidget* titleBar = new QWidget(&dlg);
                titleBar->setFixedHeight(40);
                titleBar->setStyleSheet("QWidget { background-color: #0d2a1e; border-bottom: 1px solid #00cc88; }");
                QHBoxLayout* titleLayout = new QHBoxLayout(titleBar);
                titleLayout->setContentsMargins(15, 0, 10, 0);

                QLabel* titleLabel = new QLabel(tr("编辑顶部文字"), titleBar);
                titleLabel->setStyleSheet("QLabel { color: #00cc88; font-size: 14px; font-weight: bold; }");
                titleLayout->addWidget(titleLabel);
                titleLayout->addStretch();

                // 关闭按钮
                QPushButton* closeBtn = new QPushButton("×", titleBar);
                closeBtn->setFixedSize(30, 30);
                closeBtn->setStyleSheet(
                    "QPushButton { background: transparent; color: #00cc88; border: none; font-size: 20px; }"
                    "QPushButton:hover { background-color: #ff4444; color: white; }"
                );
                connect(closeBtn, &QPushButton::clicked, &dlg, &QDialog::reject);
                titleLayout->addWidget(closeBtn);

                mainLayout->addWidget(titleBar);

                // 内容区域
                QWidget* contentWidget = new QWidget(&dlg);
                contentWidget->setStyleSheet("QWidget { background-color: #1e1e1e; }");
                QVBoxLayout* contentLayout = new QVBoxLayout(contentWidget);
                contentLayout->setContentsMargins(20, 20, 20, 20);
                contentLayout->setSpacing(15);

                // 提示文字
                QLabel* promptLabel = new QLabel(tr("顶部叠加文字："), contentWidget);
                promptLabel->setStyleSheet("QLabel { color: #e0e0e0; font-size: 13px; }");
                contentLayout->addWidget(promptLabel);

                // 输入框
                QLineEdit* inputEdit = new QLineEdit(overlayText_, contentWidget);
                inputEdit->setFixedHeight(36);  // 增加输入框高度到 36px
                inputEdit->setAlignment(Qt::AlignCenter);  // 文字居中显示
                inputEdit->setStyleSheet(
                    "QLineEdit {"
                    "    background-color: white;"  // 白色背景
                    "    color: black;"  // 黑色文字
                    "    border: 1px solid #00cc88;"
                    "    border-radius: 3px;"
                    "    padding: 8px;"
                    "    font-size: 14px;"  // 字体也增大到 14px
                    "    selection-background-color: #00cc88;"
                    "}"
                );
                contentLayout->addWidget(inputEdit);

                contentLayout->addStretch();

                // 按钮区域
                QHBoxLayout* buttonLayout = new QHBoxLayout();
                buttonLayout->setSpacing(10);
                buttonLayout->addStretch();

                QPushButton* okBtn = new QPushButton(tr("确定"), contentWidget);
                okBtn->setFixedSize(80, 32);
                okBtn->setStyleSheet(
                    "QPushButton {"
                    "    background-color: #0d2a1e;"
                    "    color: #00cc88;"
                    "    border: 1px solid #00cc88;"
                    "    border-radius: 3px;"
                    "    font-size: 13px;"
                    "}"
                    "QPushButton:hover {"
                    "    background-color: #00cc88;"
                    "    color: #1e1e1e;"
                    "}"
                );
                connect(okBtn, &QPushButton::clicked, &dlg, &QDialog::accept);
                buttonLayout->addWidget(okBtn);

                QPushButton* cancelBtn = new QPushButton(tr("取消"), contentWidget);
                cancelBtn->setFixedSize(80, 32);
                cancelBtn->setStyleSheet(
                    "QPushButton {"
                    "    background-color: #2d2d2d;"
                    "    color: #a0a0a0;"
                    "    border: 1px solid #555;"
                    "    border-radius: 3px;"
                    "    font-size: 13px;"
                    "}"
                    "QPushButton:hover {"
                    "    background-color: #3d3d3d;"
                    "    color: #e0e0e0;"
                    "}"
                );
                connect(cancelBtn, &QPushButton::clicked, &dlg, &QDialog::reject);
                buttonLayout->addWidget(cancelBtn);

                contentLayout->addLayout(buttonLayout);
                mainLayout->addWidget(contentWidget);

                // 标题栏拖动功能 - 使用栈变量避免堆泄漏
                QPoint dragPos;
                bool isDragging = false;

                // 为标题栏安装事件过滤器以实现拖动
                struct TitleBarEventFilter : public QObject {
                    QDialog* dialog;
                    QPoint* dragPosition;
                    bool* dragging;

                    bool eventFilter(QObject* obj, QEvent* event) override {
                        if (event->type() == QEvent::MouseButtonPress) {
                            QMouseEvent* me = static_cast<QMouseEvent*>(event);
                            if (me->button() == Qt::LeftButton) {
                                *dragging = true;
                                *dragPosition = me->globalPos() - dialog->frameGeometry().topLeft();
                                return true;
                            }
                        } else if (event->type() == QEvent::MouseMove && *dragging) {
                            QMouseEvent* me = static_cast<QMouseEvent*>(event);
                            dialog->move(me->globalPos() - *dragPosition);
                            return true;
                        } else if (event->type() == QEvent::MouseButtonRelease) {
                            *dragging = false;
                        }
                        return QObject::eventFilter(obj, event);
                    }
                };

                auto* titleBarFilter = new TitleBarEventFilter();
                titleBarFilter->dialog = &dlg;
                titleBarFilter->dragPosition = &dragPos;
                titleBarFilter->dragging = &isDragging;
                titleBarFilter->setParent(&dlg);
                titleBar->installEventFilter(titleBarFilter);

                if (dlg.exec() == QDialog::Accepted) {
                    QString newText = inputEdit->text();
                    qDebug() << "[VideoWidget] Dialog returned: ok=true newText=" << newText;
                    setOverlayText(newText);
                    cameraView_->setOverlayText(newText);
                } else {
                    qDebug() << "[VideoWidget] Dialog returned: ok=false";
                }
                return true;
            }
        }

        // 单击、移动、释放事件转发给父控件用于窗口拖动
        if (event->type() == QEvent::MouseButtonPress ||
            event->type() == QEvent::MouseMove ||
            event->type() == QEvent::MouseButtonRelease) {

            QMouseEvent* mouseEvent = static_cast<QMouseEvent*>(event);
            qDebug() << "[VideoWidget] eventFilter caught" << event->type() << "button=" << mouseEvent->button() << "pos=" << mouseEvent->pos();

            // 转发给父控件（MultiCameraVideoGrid）
            if (parentWidget()) {
                QMouseEvent parentEvent(event->type(), mapToParent(mouseEvent->pos()), mouseEvent->globalPos(),
                                       mouseEvent->button(), mouseEvent->buttons(), mouseEvent->modifiers());
                if (QCoreApplication::sendEvent(parentWidget(), &parentEvent)) {
                    qDebug() << "[VideoWidget] Parent handled the event";
                    return true;  // 父控件处理了事件
                }
            }
        }
    }

    if (obj == infoLabel_ && event->type() == QEvent::MouseButtonDblClick) {
        qDebug() << "[VideoWidget] Double-click detected on infoLabel_!";
        QMouseEvent* mouseEvent = static_cast<QMouseEvent*>(event);
        if (mouseEvent->button() == Qt::LeftButton) {
            qDebug() << "[VideoWidget] Left button double-click, current overlayText:" << overlayText_;

            // 双击编辑叠加文字
            bool ok;
            QString newText = QInputDialog::getText(this, tr("编辑顶部文字"),
                                                     tr("顶部叠加文字："),
                                                     QLineEdit::Normal,
                                                     overlayText_, &ok);
            qDebug() << "[VideoWidget] Dialog returned: ok=" << ok << "newText=" << newText;

            if (ok) {
                qDebug() << "[VideoWidget] Calling setOverlayText with:" << newText;
                setOverlayText(newText);
            }
            return true;  // 事件已处理
        }
    }
    return QWidget::eventFilter(obj, event);
}

void VideoWindowWidget::paintEvent(QPaintEvent* event)
{
    // 选中提示已改由子控件 selectedTip_ 显示（画面下方，绿底橙字），这里不再绘制
    QWidget::paintEvent(event);
}

void VideoWindowWidget::resizeEvent(QResizeEvent* event)
{
    QWidget::resizeEvent(event);

    // 重新定位信息标签和全屏按钮
    if (infoLabel_) {
        infoLabel_->move(8, 8);
    }
    if (fullscreenBtn_) {
        fullscreenBtn_->move(width() - fullscreenBtn_->width() - 8, 8);
    }
    layoutSelectedTip();
}

void VideoWindowWidget::changeEvent(QEvent* event)
{
    QWidget::changeEvent(event);

    // 语言切换时，如果文字未被用户修改过（仍为默认值），则更新为新语言的翻译
    // 语言切换时刷新提示条文字
    if (event->type() == QEvent::LanguageChange && selectedTip_) {
        selectedTip_->setText(tr("当前选中相机"));
    }

    if (event->type() == QEvent::LanguageChange && isDefaultOverlayText_) {
        overlayText_ = tr("双击改动文字信息");
        if (cameraView_) {
            cameraView_->setOverlayText(overlayText_);
        }
        update(); // 触发重绘
    }

    // 独立显示窗口标题随语言切换刷新（窗口标题栏文字由 windowTitleChanged 同步）
    if (event->type() == QEvent::LanguageChange && detachedWin_) {
        detachedWin_->setWindowTitle(tr("相机 %1").arg(cameraView_ ? cameraView_->sn() : QString()));
    }
}

// ==================== MultiCameraVideoGrid ====================

MultiCameraVideoGrid::MultiCameraVideoGrid(QWidget* parent)
    : QWidget(parent)
{
    // 设置黑色背景
    setStyleSheet("background-color: #000000;");

    // 设置最小尺寸，确保窗口可见
    setMinimumSize(640, 480);
}

void MultiCameraVideoGrid::setLayoutManager(MultiCameraLayoutManager* layoutMgr)
{
    layoutMgr_ = layoutMgr;
}

void MultiCameraVideoGrid::addCameraWindow(CameraView* cameraView)
{
    QString sn = cameraView->sn();

    qDebug() << "[VideoGrid] addCameraWindow called for SN:" << sn;

    if (windows_.contains(sn)) {
        qDebug() << "[VideoGrid] WARNING: Window already exists for SN:" << sn << "- skipping duplicate creation";
        return; // 已存在
    }

    qDebug() << "[VideoGrid] Creating new VideoWindowWidget for SN:" << sn;

    // 创建窗口包装器
    VideoWindowWidget* window = new VideoWindowWidget(cameraView, this);
    window->hide(); // 初始隐藏，等待布局计算后显示

    // 连接信号
    connect(window, &VideoWindowWidget::clicked, this, &MultiCameraVideoGrid::onWindowClicked);
    connect(window, &VideoWindowWidget::requestFullscreen, this, &MultiCameraVideoGrid::onFullscreenRequested);

    windows_[sn] = window;

    qDebug() << "[VideoGrid] VideoWindowWidget created and added to windows_ map. Total windows:" << windows_.size();

    // 将 ZoomPanImageView 设置为窗口的子控件
    ZoomPanImageView* videoView = cameraView->view();
    if (videoView) {
        videoView->setParent(window);
        // 视频视图填满整个窗口，不内缩
        videoView->setGeometry(0, 0, window->width(), window->height());
        videoView->show();
    }
}

void MultiCameraVideoGrid::removeCameraWindow(const QString& sn)
{
    VideoWindowWidget* window = windows_.value(sn, nullptr);
    if (!window) {
        return;
    }

    windows_.remove(sn);
    // 视频视图归 CameraView 所有（~CameraView 会 delete view_），必须先从窗口摘出来，
    // 否则窗口销毁时会连带删除它，之后 ~CameraView 再 delete 就是重复释放。
    // 窗口里的 cameraView_ 在 CameraView 销毁后即为悬空指针，所以这里立即隐藏窗口并断开事件过滤。
    if (CameraView* cv = window->cameraView()) {
        if (ZoomPanImageView* v = cv->view()) {
            v->removeEventFilter(window);
            v->hide();
            v->setParent(nullptr);
        }
    }
    window->hide();
    window->deleteLater();

    // 如果移除的是选中的窗口，清除选中状态
    if (selectedSn_ == sn) {
        selectedSn_.clear();
    }

    // 重新计算布局
    applyCurrentLayout();
}

void MultiCameraVideoGrid::setSelectedCamera(const QString& sn)
{
    qDebug() << "[VideoGrid] setSelectedCamera called, SN:" << sn << "current selectedSn_:" << selectedSn_;
    qDebug() << "[VideoGrid] windows_.contains(sn):" << windows_.contains(sn) << "windows_.size():" << windows_.size();

    if (selectedSn_ == sn) {
        qDebug() << "[VideoGrid] Same camera already selected, returning";
        return;
    }

    // 取消之前选中的窗口
    if (!selectedSn_.isEmpty()) {
        VideoWindowWidget* prevWindow = windows_.value(selectedSn_, nullptr);
        if (prevWindow) {
            qDebug() << "[VideoGrid] Deselecting previous window:" << selectedSn_;
            prevWindow->setSelected(false);
        } else {
            qDebug() << "[VideoGrid] Previous window not found for SN:" << selectedSn_;
        }
    }

    // 选中新窗口
    selectedSn_ = sn;
    VideoWindowWidget* newWindow = windows_.value(sn, nullptr);
    if (newWindow) {
        qDebug() << "[VideoGrid] Selecting new window:" << sn;
        newWindow->setSelected(true);
    } else {
        qDebug() << "[VideoGrid] ERROR: New window not found for SN:" << sn;
    }

    emit cameraSelected(sn);
}

VideoWindowWidget* MultiCameraVideoGrid::getWindow(const QString& sn) const
{
    return windows_.value(sn, nullptr);
}

void MultiCameraVideoGrid::updateLayout(const QList<QString>& activeStreamingSns)
{
    currentActiveSns_ = activeStreamingSns;
    applyCurrentLayout();
}

void MultiCameraVideoGrid::applyCurrentLayout()
{
    if (!layoutMgr_) {
        return;
    }

    // 更新布局管理器的显示区域
    layoutMgr_->setDisplayArea(rect());

    // 计算布局
    QList<VideoWindowLayout> layouts = layoutMgr_->calculateLayout(currentActiveSns_);

    // 隐藏所有窗口
    for (auto* window : windows_) {
        window->hide();
    }

    // 应用布局
    for (const VideoWindowLayout& layout : layouts) {
        VideoWindowWidget* window = windows_.value(layout.sn, nullptr);
        if (window && layout.visible) {
            window->setGeometry(layout.geometry);
            window->show();

            // 同步 ZoomPanImageView 的尺寸
            ZoomPanImageView* videoView = window->videoView();
            if (videoView) {
                // 视频视图填满窗口几何区域，不内缩
                videoView->setGeometry(0, 0, layout.geometry.width(), layout.geometry.height());
            }

            // 更新信息（同时保证选中提示条始终在视频视图之上）
            window->updateInfo();
            window->raiseSelectedTip();
        }
    }
}

void MultiCameraVideoGrid::resizeEvent(QResizeEvent* event)
{
    QWidget::resizeEvent(event);
    applyCurrentLayout();
}

// 重写鼠标事件，让父窗口（HudWindow）的 eventFilter 能够处理全屏模式下的窗口拖动和调整尺寸
void MultiCameraVideoGrid::mousePressEvent(QMouseEvent* event)
{
    qDebug() << "[VideoGrid] mousePressEvent - pos:" << event->pos() << "button:" << event->button() << "globalPos:" << event->globalPos();

    // 先让父窗口的事件过滤器处理（用于全屏模式下的窗口拖动）
    // 父窗口是 HudWindow，它在 videoContainer_ (this) 上安装了 eventFilter
    // 我们需要手动触发那个 eventFilter
    if (parent()) {
        // 创建一个MouseButtonPress事件并发送给 parent，这会触发 HudWindow::eventFilter
        QMouseEvent parentEvent(event->type(), event->pos(), event->globalPos(),
                               event->button(), event->buttons(), event->modifiers());
        // 发送给父窗口，让它的 eventFilter(this, &parentEvent) 被调用
        if (QCoreApplication::sendEvent(parent(), &parentEvent)) {
            qDebug() << "[VideoGrid] Parent handled the event";
            event->accept();
            return;
        }
    }

    QWidget::mousePressEvent(event);
}

void MultiCameraVideoGrid::mouseMoveEvent(QMouseEvent* event)
{
    // 同样转发移动事件给父窗口
    if (parent()) {
        QMouseEvent parentEvent(event->type(), event->pos(), event->globalPos(),
                               event->button(), event->buttons(), event->modifiers());
        if (QCoreApplication::sendEvent(parent(), &parentEvent)) {
            event->accept();
            return;
        }
    }

    QWidget::mouseMoveEvent(event);
}

void MultiCameraVideoGrid::mouseReleaseEvent(QMouseEvent* event)
{
    // 同样转发释放事件给父窗口
    if (parent()) {
        QMouseEvent parentEvent(event->type(), event->pos(), event->globalPos(),
                               event->button(), event->buttons(), event->modifiers());
        if (QCoreApplication::sendEvent(parent(), &parentEvent)) {
            event->accept();
            return;
        }
    }

    QWidget::mouseReleaseEvent(event);
}

void MultiCameraVideoGrid::onWindowClicked(const QString& sn)
{
    setSelectedCamera(sn);
}

void MultiCameraVideoGrid::onFullscreenRequested(const QString& sn)
{
    emit cameraFullscreenRequested(sn);
}
