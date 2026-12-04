#include "phone.h"

#include <QAbstractButton>
#include <QApplication>
#include <QBoxLayout>
#include <QDialog>
#include <QDialogButtonBox>
#include <QEvent>
#include <QLayout>
#include <QScreen>
#include <QTimer>
#include <QWidget>

#ifdef Q_OS_ANDROID
#  include <QJniObject>
#endif

namespace {

#ifdef Q_OS_ANDROID
bool g_enabled = true;
#else
bool g_enabled = qEnvironmentVariableIntValue("P2P_PHONE") != 0;
#endif

// Marge autour d'un dialogue, en pixels indépendants de la densité
constexpr int Margin = 8;

int availableWidth(const QWidget *window)
{
    const QScreen *screen = window->screen() ? window->screen() : QGuiApplication::primaryScreen();
    return screen ? screen->availableGeometry().width() - 2 * Margin : QWIDGETSIZE_MAX;
}

// Rangée de boutons plus large que l'écran (Membres : six boutons) : les uns sous les autres, plutôt qu'écrasés
void stackWideButtons(QWidget *window)
{
    const int width = availableWidth(window);
    for (QDialogButtonBox *box : window->findChildren<QDialogButtonBox *>())
        if (box->orientation() == Qt::Horizontal && box->sizeHint().width() > width)
            box->setOrientation(Qt::Vertical);
    // Rangées faites à la main : seulement des boutons (et des espaces)
    for (QBoxLayout *row : window->findChildren<QBoxLayout *>()) {
        if (row->direction() != QBoxLayout::LeftToRight || row->sizeHint().width() <= width)
            continue;
        bool onlyButtons = true;
        for (int i = 0; i < row->count() && onlyButtons; ++i)
            if (QLayoutItem *item = row->itemAt(i); !item->spacerItem())
                onlyButtons = qobject_cast<QAbstractButton *>(item->widget()) != nullptr;
        if (onlyButtons)
            row->setDirection(QBoxLayout::TopToBottom);
    }
}

class DialogFitter : public QObject
{
public:
    using QObject::QObject;

protected:
    bool eventFilter(QObject *watched, QEvent *event) override
    {
        if (event->type() == QEvent::Show && g_enabled && watched->isWidgetType()) {
            auto *w = static_cast<QWidget *>(watched);
            if (w->isWindow() && qobject_cast<QDialog *>(w)) {
                stackWideButtons(w);
                // Après l'affichage : certains dialogues (QMessageBox) calculent leur taille en s'affichant
                QTimer::singleShot(0, w, [w] { Phone::fitToScreen(w); });
            }
        }
        return false;
    }
};

} // namespace

bool Phone::enabled()
{
    return g_enabled;
}

void Phone::setEnabled(bool on)
{
    g_enabled = on;
}

void Phone::install()
{
    static bool installed = false;
    if (installed || !qApp)
        return;
    installed = true;
    qApp->installEventFilter(new DialogFitter(qApp));
}

void Phone::fitToScreen(QWidget *window)
{
    const QScreen *screen = window->screen() ? window->screen() : QGuiApplication::primaryScreen();
    if (!screen)
        return;
    const QRect avail = screen->availableGeometry();
    const int maxWidth = avail.width() - 2 * Margin, maxHeight = avail.height() - 2 * Margin;
    const QRect frame = window->frameGeometry();
    if (frame.width() <= avail.width() && frame.height() <= avail.height() && avail.contains(frame))
        return; // déjà dans l'écran : rien à changer
    // Largeurs minimales choisies pour un écran d'ordinateur (zone de texte de 480 pixels…)
    for (QWidget *w : window->findChildren<QWidget *>())
        if (w->minimumWidth() > maxWidth)
            w->setMinimumWidth(maxWidth);
    // Un contenu qui ne se replie pas (case à cocher longue) ne doit pas élargir la fenêtre au-delà de l'écran : il
    // est coupé plutôt que de faire déborder tout le dialogue
    if (QLayout *layout = window->layout(); layout && layout->minimumSize().width() > maxWidth)
        layout->setSizeConstraint(QLayout::SetNoConstraint);
    window->setMinimumSize(qMin(window->minimumWidth(), maxWidth), qMin(window->minimumHeight(), maxHeight));
    window->setMaximumSize(maxWidth, maxHeight);
    QSize size = window->sizeHint().expandedTo(window->size()).boundedTo(QSize(maxWidth, maxHeight));
    if (window->layout() && window->layout()->hasHeightForWidth())
        size.setHeight(qMin(maxHeight, qMax(size.height(), window->layout()->totalHeightForWidth(size.width()))));
    window->resize(size);
    window->move(avail.center() - QPoint(size.width() / 2, size.height() / 2));
}

void Phone::moveToBack()
{
#ifdef Q_OS_ANDROID
    QNativeInterface::QAndroidApplication::runOnAndroidMainThread([] {
        const QJniObject activity = QNativeInterface::QAndroidApplication::context();
        activity.callMethod<jboolean>("moveTaskToBack", "(Z)Z", jboolean(true));
    });
#endif
}
