#include "phone.h"
#include "touchmode.h"

#include <QAbstractButton>
#include <QAbstractItemView>
#include <QAbstractScrollArea>
#include <QApplication>
#include <QBoxLayout>
#include <QDialog>
#include <QDialogButtonBox>
#include <QEvent>
#include <QLayout>
#include <QPlainTextEdit>
#include <QScreen>
#include <QScroller>
#include <QSettings>
#include <QTextEdit>
#include <QTimer>
#include <QWidget>

#ifdef Q_OS_ANDROID
#  include <QJniEnvironment>
#  include <QJniObject>
#endif

namespace {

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

#ifdef Q_OS_ANDROID
std::function<void()> g_onCheck;

// Appelé par Android (CheckService), hors du fil de Qt
void JNICALL checkStarted(JNIEnv *, jclass)
{
    QMetaObject::invokeMethod(qApp, [] {
        if (g_onCheck)
            g_onCheck();
    }, Qt::QueuedConnection);
}
#endif

class DialogFitter : public QObject
{
public:
    using QObject::QObject;

protected:
    bool eventFilter(QObject *watched, QEvent *event) override
    {
        if (event->type() == QEvent::Polish && TouchMode::enabled())
            if (auto *area = qobject_cast<QAbstractScrollArea *>(watched))
                Phone::enableTouchScroll(area);
        if (event->type() == QEvent::Show && TouchMode::enabled() && watched->isWidgetType()) {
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
    return TouchMode::enabled();
}

void Phone::setEnabled(bool on)
{
    TouchMode::setEnabled(on);
}

void Phone::install()
{
    static bool installed = false;
    if (installed || !qApp)
        return;
    installed = true;
    qApp->installEventFilter(new DialogFitter(qApp));
}

void Phone::enableTouchScroll(QAbstractScrollArea *area)
{
    // Zone de saisie : le doigt y sélectionne le texte
    if (const auto *edit = qobject_cast<QTextEdit *>(area); edit && !edit->isReadOnly())
        return;
    if (const auto *edit = qobject_cast<QPlainTextEdit *>(area); edit && !edit->isReadOnly())
        return;
    if (QScroller::hasScroller(area->viewport()))
        return;
    if (auto *view = qobject_cast<QAbstractItemView *>(area)) { // au pixel près, pas d'élément en élément
        view->setVerticalScrollMode(QAbstractItemView::ScrollPerPixel);
        view->setHorizontalScrollMode(QAbstractItemView::ScrollPerPixel);
    }
    // Android transmet le doigt comme une souris : glisser, bouton enfoncé, fait défiler (un appui bref reste un clic)
    QScroller::grabGesture(area->viewport(), QScroller::LeftMouseButtonGesture);
    QScrollerProperties props = QScroller::scroller(area->viewport())->scrollerProperties();
    props.setScrollMetric(QScrollerProperties::VerticalOvershootPolicy, QScrollerProperties::OvershootAlwaysOff);
    props.setScrollMetric(QScrollerProperties::HorizontalOvershootPolicy, QScrollerProperties::OvershootAlwaysOff);
    QScroller::scroller(area->viewport())->setScrollerProperties(props);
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

#ifdef Q_OS_ANDROID
namespace {

void callOnline(bool on)
{
    QJniObject::callStaticMethod<void>("org/p2pchat/Background", "setOnline", "(Landroid/content/Context;Z)V",
                                       QNativeInterface::QAndroidApplication::context().object(), jboolean(on));
}

// once : au démarrage, une seule fois (refusée, la demande ne revient qu'en réactivant la connexion permanente)
void requestBatteryExemption(bool once)
{
    QSettings settings;
    if (once && settings.value("android/batteryAsked").toBool())
        return;
    if (QJniObject::callStaticMethod<jboolean>("org/p2pchat/Background", "requestBatteryExemption",
                                               "(Landroid/content/Context;)Z",
                                               QNativeInterface::QAndroidApplication::context().object()))
        settings.setValue("android/batteryAsked", true);
}

} // namespace
#endif

void Phone::setOnline(bool on)
{
#ifdef Q_OS_ANDROID
    callOnline(on);
    if (on)
        requestBatteryExemption(false);
#else
    Q_UNUSED(on)
#endif
}

void Phone::quit()
{
#ifdef Q_OS_ANDROID
    // Sur le fil d'Android : Qt y est arrêté, ce fil-ci attendu (cf. ChatActivity)
    QNativeInterface::QAndroidApplication::runOnAndroidMainThread([] {
        QJniObject::callStaticMethod<void>("org/p2pchat/Background", "quit", "(Landroid/content/Context;)V",
                                           QNativeInterface::QAndroidApplication::context().object());
    });
#endif
}

void Phone::openOnlineNotificationSettings()
{
#ifdef Q_OS_ANDROID
    QJniObject::callStaticMethod<void>("org/p2pchat/Background", "openOnlineChannel", "(Landroid/content/Context;)V",
                                       QNativeInterface::QAndroidApplication::context().object());
#endif
}

void Phone::startBackgroundChecks(std::function<void()> onCheck, bool online)
{
#ifdef Q_OS_ANDROID
    g_onCheck = std::move(onCheck);
    QJniEnvironment env;
    const JNINativeMethod methods[] = {{"checkStarted", "()V", reinterpret_cast<void *>(checkStarted)}};
    if (!env.registerNativeMethods("org/p2pchat/Background", methods, 1))
        return;
    const QStringList texts{
        QCoreApplication::translate("Phone", "Messages"),
        QCoreApplication::translate("Phone", "Vérification des messages"),
        QCoreApplication::translate("Phone", "Vérification des messages…"),
        QCoreApplication::translate("Phone", "Messages non vérifiés"),
        QCoreApplication::translate("Phone", "Android a fermé P2P Chat : les messages ne sont plus vérifiés. "
                                             "Touchez pour le rouvrir."),
        QCoreApplication::translate("Phone", "Connexion permanente"),
        QCoreApplication::translate("Phone", "Connecté : les messages arrivent dès leur envoi")};
    const jobjectArray array = env->NewObjectArray(jsize(texts.size()), env.findClass("java/lang/String"), nullptr);
    for (int i = 0; i < texts.size(); ++i)
        env->SetObjectArrayElement(array, i, QJniObject::fromString(texts.at(i)).object<jstring>());
    const QJniObject context = QNativeInterface::QAndroidApplication::context();
    QJniObject::callStaticMethod<void>("org/p2pchat/Background", "start",
                                       "(Landroid/content/Context;[Ljava/lang/String;)V", context.object(), array);
    env->DeleteLocalRef(array);
    const auto setActive = [](Qt::ApplicationState state) {
        QJniObject::callStaticMethod<void>("org/p2pchat/Background", "setActive", "(Z)V",
                                           jboolean(state == Qt::ApplicationActive));
    };
    QObject::connect(qApp, &QGuiApplication::applicationStateChanged, qApp, setActive);
    setActive(QGuiApplication::applicationState());
    if (online)
        callOnline(true);
    // Autorisations, une fois la fenêtre affichée : notifications, puis (connexion permanente) exclusion de
    // l'optimisation de la batterie, après la réponse à la première s'il a fallu la demander (de retour à l'écran)
    QTimer::singleShot(2000, qApp, [online] {
        const bool asked = QJniObject::callStaticMethod<jboolean>(
            "org/p2pchat/Background", "requestNotifications", "(Landroid/content/Context;)Z",
            QNativeInterface::QAndroidApplication::context().object());
        if (!online)
            return;
        if (!asked) {
            requestBatteryExemption(true);
            return;
        }
        auto *wait = new QObject(qApp);
        QObject::connect(qApp, &QGuiApplication::applicationStateChanged, wait, [wait](Qt::ApplicationState state) {
            if (state != Qt::ApplicationActive)
                return;
            wait->deleteLater();
            requestBatteryExemption(true);
        });
    });
#else
    Q_UNUSED(onCheck)
    Q_UNUSED(online)
#endif
}
