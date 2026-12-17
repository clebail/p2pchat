#include "appstyle.h"
#include "appview.h"
#include "chatview.h"
#include "composer.h"
#include "conversations.h"
#include "crypto.h"
#include "groupstore.h"
#include "mainwindow.h"
#include "package.h"
#include "phone.h"
#include "terminalsharing.h"
#include "theme.h"

#include <QApplication>
#include <QBoxLayout>
#include <QDialog>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMenu>
#include <QMessageBox>
#include <QSettings>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QPushButton>
#include <QTimer>
#include <QToolButton>
#include <QWidgetAction>
#include <QRegularExpression>
#include <QScreen>
#include <QScroller>
#include <QScopeGuard>
#include <QtTest>

#include <memory>

// La fenêtre principale, hors écran, sur des réglages et un dossier de données à part. Tor ne démarre pas
// (exécutable forcé qui échoue aussitôt) : rien ne part sur le réseau.
class TestMainWindow : public QObject
{
    Q_OBJECT

private:
    std::unique_ptr<MainWindow> m_window;

    QMenu *mainMenu() const
    {
        for (QToolButton *b : m_window->findChildren<QToolButton *>())
            if (b->menu() && b->menu()->actions().size() > 10)
                return b->menu();
        return nullptr;
    }
    static QAction *action(QMenu *menu, const QString &text)
    {
        for (QAction *a : menu->actions())
            if (a->text() == text)
                return a;
        return nullptr;
    }
    // Ce que le menu montre à son ouverture (états recalculés par aboutToShow)
    QMenu *openedMainMenu() const
    {
        QMenu *menu = mainMenu();
        if (menu)
            emit menu->aboutToShow();
        return menu;
    }
    QWidget *named(const QString &objectName) const { return m_window->findChild<QWidget *>(objectName); }

private slots:
    void initTestCase()
    {
        QSettings s;
        s.setValue("nickname", "Testeur");
        s.setValue("torPath", QFileInfo::exists("/bin/false") ? QStringLiteral("/bin/false") : QStringLiteral("absent"));
        s.setValue("language", "fr");
    }

    void init()
    {
        m_window = std::make_unique<MainWindow>();
        m_window->resize(900, 700);
        m_window->show();
        QVERIFY(QTest::qWaitForWindowExposed(m_window.get()));
        // Fenêtre active : sans elle, les raccourcis (Ctrl+F) ne partent pas (Qt 5 hors écran)
        m_window->activateWindow();
        QVERIFY(QTest::qWaitForWindowActive(m_window.get()));
    }

    void cleanup() { m_window.reset(); }

    void startsOnTheHomePage()
    {
        QVERIFY(named("home")->isVisible());
        QCOMPARE(qobject_cast<QLabel *>(named("title"))->text(), QString("P2P Chat"));
        auto *list = m_window->findChild<QListWidget *>("convList");
        QVERIFY(list);
        QCOMPARE(list->count(), 1);
        QCOMPARE(list->item(0)->text(), QString("Conversation vierge"));
        QVERIFY(!list->item(0)->icon().isNull()); // rond avec l'initiale
        // Tor n'a pas pu démarrer : c'est dit dans la ligne d'état
        QTRY_VERIFY(qobject_cast<QLabel *>(named("subtitle"))->text().contains("Tor"));
    }

    // Hors d'un groupe : rien à administrer, personne à inviter directement
    void unavailableActionsAreDisabled()
    {
        QMenu *menu = openedMainMenu();
        QVERIFY(menu);
        for (const char *text : {"Renommer la conversation…", "Avatar de la conversation…", "Nouvelle conversation avec…"}) {
            QAction *a = action(menu, QString::fromUtf8(text));
            QVERIFY2(a, text);
            QVERIFY2(!a->isEnabled(), text);
        }
        QVERIFY(action(menu, "Créer la conversation et inviter…")); // pas encore de groupe
        QVERIFY(!action(menu, "Quitter la conversation…")->isVisible());
        QVERIFY(action(menu, "Supprimer la conversation…")->isVisible());
        QVERIFY(action(menu, "Changer d'avatar…")->isEnabled());
    }

    // Proposition de console, ouverte sans prévenir par un autre membre : Entrée refuse ; retirée, elle se ferme
    void consoleOfferIsRefusedByDefault()
    {
        auto *sharing = m_window->findChild<TerminalSharing *>();
        QVERIFY(sharing);
        const auto box = [&] { return m_window->findChild<QMessageBox *>(); };
        emit sharing->offerReceived("m.onion", "Mallory", true);
        QVERIFY(box() && box()->isVisible());
        QVERIFY(box()->defaultButton());
        QCOMPARE(box()->buttonRole(box()->defaultButton()), QMessageBox::RejectRole);
        emit sharing->offerWithdrawn();
        QTRY_VERIFY(!box());
    }

    // Une action désactivée doit se voir : texte nettement plus clair (le style de l'application l'imposait
    // naguère à toutes les actions)
    void disabledActionsLookGreyed()
    {
        QMenu menu;
        menu.setStyleSheet(AppStyle::styleSheet());
        menu.addAction("Action disponible");
        menu.addAction("Action indisponible")->setEnabled(false);
        menu.adjustSize();
        const QImage img = menu.grab().toImage();
        auto darkest = [&img](int top, int bottom) {
            int d = 255;
            for (int y = top; y < bottom; ++y)
                for (int x = 4; x < img.width() - 4; ++x)
                    d = qMin(d, qGray(img.pixel(x, y)));
            return d;
        };
        const int half = img.height() / 2;
        const int enabled = darkest(4, half - 4), disabled = darkest(half + 4, img.height() - 4);
        if (enabled > 200)
            QSKIP("texte non rendu par cette plateforme (offscreen de Qt 5 sous Windows)");
        QVERIFY2(disabled - enabled > 60, qPrintable(QStringLiteral("gris %1 contre %2").arg(disabled).arg(enabled)));
    }

    void submenus()
    {
        QMenu *menu = openedMainMenu();
        QMenu *language = action(menu, "Langue")->menu();
        QCOMPARE(language->actions().size(), 3);
        QVERIFY(language->actions().at(1)->isChecked()); // réglé sur le français
        QCOMPARE(language->actions().at(2)->text(), QString("English"));

        QMenu *spelling = action(menu, "Correcteur orthographique")->menu();
        emit spelling->aboutToShow();
        QVERIFY(!spelling->actions().isEmpty());
        QMenu *notifications = action(menu, "Notifications")->menu();
        emit notifications->aboutToShow();
        QVERIFY(!notifications->actions().isEmpty());

        // Postes liés : ce poste ne peut plus être lié une fois présenté sous sa propre identité
        QMenu *devices = action(menu, "Mes postes")->menu();
        emit devices->aboutToShow();
        QVERIFY(action(devices, "Lier un autre poste…")->isEnabled());
        QVERIFY(action(devices, "Lier ce poste à mon compte…")->isEnabled());
        QVERIFY(action(devices, "Dossiers synchronisés…")->isEnabled());
        QSettings().setValue("identity/personAnnounced", true);
        emit devices->aboutToShow();
        QVERIFY(action(devices, "Lier ce poste à mon compte…")->isEnabled()); // explique pourquoi c'est impossible
        QSettings().remove("identity/personAnnounced");
    }

    void searchOpensAndCloses()
    {
        QWidget *bar = named("searchBar");
        QVERIFY(!bar->isVisible());
        QTest::keySequence(m_window.get(), QKeySequence::Find);
        QTRY_VERIFY(bar->isVisible());
        auto *edit = m_window->findChild<QLineEdit *>("searchEdit");
        QTRY_VERIFY(edit->hasFocus());
        QTest::keyClick(edit, Qt::Key_Escape);
        QTRY_VERIFY(!bar->isVisible());
    }

    // Fenêtre étroite : la colonne se replie ; large : elle revient
    void sidebarFollowsWidth()
    {
        QWidget *sidebar = named("sidebar");
        QVERIFY(sidebar->isVisible());
        m_window->resize(500, 700);
        QTRY_VERIFY(!sidebar->isVisible());
        m_window->resize(1200, 700);
        QTRY_VERIFY(sidebar->isVisible());

        // Contenu plus large (polices de Windows) : colonne et contenu ne tiennent plus dans 640 px. La fenêtre,
        // bornée à leur largeur minimale, doit quand même replier la colonne à cette largeur.
        named("home")->setMinimumWidth(500);
        QTRY_VERIFY(m_window->minimumWidth() >= 640); // mise en page recalculée
        m_window->resize(500, 700);
        QTRY_VERIFY(!sidebar->isVisible());
        QTRY_VERIFY(m_window->minimumWidth() < 640); // colonne repliée : la fenêtre peut s'étrécir davantage
        m_window->resize(500, 700);
        QVERIFY(m_window->width() < 640);
        m_window->resize(1200, 700);
        QTRY_VERIFY(sidebar->isVisible());
    }

    // Téléphone : la liste ou la conversation, chacune en pleine largeur ; ← et la touche retour vont à la liste
    void phoneShowsOnePageAtATime()
    {
        Phone::setEnabled(true);
        const auto desktop = qScopeGuard([] { Phone::setEnabled(false); });
        Phone::install();
        m_window = std::make_unique<MainWindow>();
        m_window->resize(400, 800);
        m_window->show();
        QVERIFY(QTest::qWaitForWindowExposed(m_window.get()));
        m_window->activateWindow();
        QVERIFY(QTest::qWaitForWindowActive(m_window.get()));
        QWidget *sidebar = named("sidebar"), *home = named("home");
        QVERIFY(home->isVisible());
        QVERIFY(!sidebar->isVisible());
        // La colonne n'élargit plus la fenêtre au-delà de l'écran (Android l'agrandissait à 597 pixels sur 411)
        // En cas d'échec : les widgets visibles trop larges, pour trouver le coupable (polices et style varient)
        QStringList wide{QString::number(m_window->minimumSizeHint().width())};
        if (m_window->minimumSizeHint().width() > 400)
            for (QWidget *w : m_window->findChildren<QWidget *>())
                if (w->isVisible() && qMax(w->minimumSizeHint().width(), w->minimumWidth()) > 340)
                    wide << QStringLiteral("%1 « %2 » %3").arg(w->metaObject()->className(), w->objectName())
                                .arg(qMax(w->minimumSizeHint().width(), w->minimumWidth()));
        QVERIFY2(m_window->minimumSizeHint().width() <= 400, qPrintable(wide.join(QStringLiteral(" ; "))));
        QCOMPARE(m_window->width(), 400);

        QToolButton *back = nullptr;
        for (QToolButton *b : named("topBar")->findChildren<QToolButton *>())
            if (b->toolTip() == QStringLiteral("Conversations"))
                back = b;
        QVERIFY(back);
        back->click();
        QTRY_VERIFY(sidebar->isVisible());
        QVERIFY(!home->isVisible());
        QCOMPARE(sidebar->width(), m_window->width());

        // Défilement au doigt : la discussion et la liste se font glisser ; la zone de saisie garde le glisser pour
        // sélectionner le texte
        auto *list = m_window->findChild<QListWidget *>("convList");
        QVERIFY(QScroller::hasScroller(list->viewport()));
        QVERIFY(QScroller::hasScroller(m_window->findChild<ChatView *>()->viewport()));
        QVERIFY(!QScroller::hasScroller(m_window->findChild<Composer *>()->viewport()));
        // Un appui bref reste un clic
        QTest::mouseClick(list->viewport(), Qt::LeftButton, {}, list->visualItemRect(list->item(0)).center());
        QTRY_VERIFY(home->isVisible());
        QVERIFY(!sidebar->isVisible());
        QTest::keyClick(m_window.get(), Qt::Key_Back);
        QTRY_VERIFY(sidebar->isVisible());
    }

    // Téléphone : une rangée de boutons plus large que l'écran passe à la verticale, le dialogue tient dans l'écran
    void phoneDialogsFitTheScreen()
    {
        Phone::setEnabled(true);
        const auto desktop = qScopeGuard([] { Phone::setEnabled(false); });
        Phone::install();
        const int screenWidth = QGuiApplication::primaryScreen()->availableGeometry().width();
        QDialog dlg;
        auto *lay = new QVBoxLayout(&dlg);
        auto *text = new QLabel(QStringLiteral("Un texte"), &dlg);
        text->setMinimumWidth(screenWidth + 100); // largeur imposée pour un écran d'ordinateur
        lay->addWidget(text);
        auto *row = new QHBoxLayout;
        for (int i = 0; i < 6; ++i)
            row->addWidget(new QPushButton(QStringLiteral("Bouton numéro %1, bien trop long").arg(i), &dlg));
        lay->addLayout(row);
        QVERIFY(row->sizeHint().width() > screenWidth);
        dlg.show();
        QVERIFY(QTest::qWaitForWindowExposed(&dlg));
        QCOMPARE(row->direction(), QBoxLayout::TopToBottom);
        QTRY_VERIFY2(dlg.frameGeometry().width() <= screenWidth, qPrintable(QString::number(dlg.width())));
    }

    void draftSurvivesRestart()
    {
        // Une conversation de groupe (la page d'accueil n'a pas de zone de saisie), affichée
        QSettings settings;
        Conversations convs(settings, QStandardPaths::writableLocation(QStandardPaths::AppDataLocation));
        const QString id = convs.create();
        GroupStore(settings, id).setSecret("secret de test");
        settings.sync();
        auto open = [&] {
            m_window.reset();
            init();
            auto *list = m_window->findChild<QListWidget *>("convList");
            for (int i = 0; i < list->count(); ++i)
                if (list->item(i)->data(Qt::UserRole).toString() == id)
                    list->setCurrentRow(i);
            auto *input = m_window->findChild<Composer *>();
            if (!QTest::qWaitFor([input] { return input->isVisible(); }))
                return static_cast<Composer *>(nullptr);
            input->setEnabled(true); // sans Tor, pas d'adresse : écrire est désactivé
            return input;
        };
        Composer *input = open();
        QVERIFY(input);
        input->setFocus();
        QTest::keyClicks(input, "Pas fini");
        QCOMPARE(input->text(), QString("Pas fini"));
        input = open(); // enregistré en partant, sans attendre
        QVERIFY(input);
        QCOMPARE(input->text(), QString("Pas fini"));
        input->selectAll();
        QTest::keyClick(input, Qt::Key_Backspace);
        QVERIFY(input->text().isEmpty());
        QTest::qWait(1500); // enregistré une seconde après la dernière frappe
        QVERIFY(GroupStore(settings, id).draft().isEmpty());
        input = open();
        QVERIFY(input && input->text().isEmpty());
        m_window.reset();
        convs.remove(id);
    }

    // Menu 🧩 : une ligne par jeu installé, après les jeux intégrés (le go compris), refaite à chaque ouverture (sans doublon)
    void installedAppsInTheGamesMenu()
    {
        QMap<QString, QByteArray> files = Apps::Package::filesOf(":/apps/mines");
        QJsonObject m = QJsonDocument::fromJson(files.value("manifest.json")).object();
        m.insert("id", "mines-bis");
        m.insert("name", "Démineur bis");
        files.insert("manifest.json", QJsonDocument(m).toJson());
        const QString dir = QStandardPaths::writableLocation(QStandardPaths::AppDataLocation) + "/apps";
        QVERIFY(QDir().mkpath(dir));
        QFile f(dir + "/mines-bis.p2papp");
        const auto removed = qScopeGuard([&f] { f.remove(); }); // même si une comparaison échoue
        QVERIFY(f.open(QIODevice::WriteOnly));
        f.write(Apps::Package::pack(files, Ed25519::generateSeed()));
        f.close();
        cleanup();
        init(); // la bibliothèque est lue au démarrage

        QMenu *games = nullptr;
        for (QToolButton *b : m_window->findChildren<QToolButton *>())
            if (b->toolTip() == "Jeux et apps")
                games = b->menu();
        QVERIFY(games);
        auto rows = [games] {
            QStringList out;
            for (QAction *a : games->actions())
                if (auto *w = qobject_cast<QWidgetAction *>(a))
                    if (auto *row = qobject_cast<QPushButton *>(w->defaultWidget()))
                        out << row->text();
            return out;
        };
        emit games->aboutToShow();
        emit games->aboutToShow();
        const QStringList shown = rows();
        // La ligne qui commence par ce nom (description dans la langue de l'interface : cf. Package::localized)
        auto row = [&shown](const QString &name) {
            const QStringList found = shown.filter(QRegularExpression("^" + QRegularExpression::escape(name) + "(,|$)"));
            return found.size() == 1 ? int(shown.indexOf(found.first())) : -1;
        };
        const int bis = row("Démineur bis");
        QVERIFY2(bis >= 0, qPrintable(shown.join(" | ")));
        QVERIFY(row("Cocoban") >= 0 && bis > row("Cocoban"));
        QVERIFY(row("Go") >= 0 && bis > row("Go")); // le go : un jeu intégré
        QVERIFY(row("Applications installées…") > bis);
    }

    void drawnIcons()
    {
        for (const QIcon &icon : {AppStyle::moreIcon(), AppStyle::attachIcon(), AppStyle::sendIcon()})
            QVERIFY(!icon.pixmap(24, 24).isNull());
        QVERIFY(AppStyle::styleSheet().contains("QMenu::item:disabled"));
    }

    // Mode sombre du système (forcé ici) : fenêtre, conversation et palette des jeux changent aussitôt, sans
    // redémarrer ; puis le retour au clair
    void followsDarkMode()
    {
        const auto light = qScopeGuard([] { Theme::setDark(false); });
        auto centerGray = [this](const char *name) {
            const QImage img = named(name)->grab().toImage();
            return qGray(img.pixel(img.width() / 2, img.height() / 2));
        };
        QVERIFY(centerGray("topBar") > 200);
        QVERIFY(qGray(AppView::color("ink").rgb()) < 60);

        Theme::setDark(true);
        QVERIFY(!m_window->styleSheet().contains('@')); // chaque nom de couleur remplacé
        QVERIFY(m_window->styleSheet().contains(Theme::hex(Theme::colors().surface)));
        QVERIFY(centerGray("topBar") < 60);
        QVERIFY(centerGray("sidebar") < 60);
        QVERIFY(qGray(AppView::color("ink").rgb()) > 200);     // encre claire sur le fond sombre
        QCOMPARE(AppView::color("#1f1f1f"), QColor("#1f1f1f")); // une couleur donnée ne change pas

        Theme::setDark(false);
        QVERIFY(centerGray("topBar") > 200);
    }
};

int main(int argc, char *argv[])
{
    // Avant l'application : dossiers de données et réglages à part, pour ne rien toucher de l'utilisateur
    QTemporaryDir home;
#ifndef Q_OS_WIN
    qputenv("HOME", home.path().toUtf8());
    qputenv("XDG_DATA_HOME", (home.path() + "/data").toUtf8());
    qputenv("XDG_CONFIG_HOME", (home.path() + "/config").toUtf8());
#endif
    QApplication app(argc, argv);
    Theme::setDark(false); // les tests mesurent des pixels : thème clair, quel que soit celui du système
    QApplication::setOrganizationName("p2pchat-tests");
    QApplication::setApplicationName("tst_mainwindow");
    QSettings::setDefaultFormat(QSettings::IniFormat);
    QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, home.filePath("settings"));
    // Tor échoue : la fenêtre le dit dans une boîte modale (« Réessayer », « Fermer »…). Toute boîte modale est
    // fermée aussitôt, comme par Échap, sinon elle attendrait une réponse indéfiniment.
    QTimer closer;
    QObject::connect(&closer, &QTimer::timeout, [] {
        if (QWidget *modal = QApplication::activeModalWidget()) {
            if (auto *dialog = qobject_cast<QDialog *>(modal))
                dialog->reject();
            else
                modal->close();
        }
    });
    closer.start(50);
#ifdef Q_OS_WIN
    // Qt 5 sous Windows : QMessageBox::showEvent demande le menu système de la fenêtre à l'interface native de
    // la plateforme, absente en « offscreen » (pointeur nul, plantage). Ce qu'il fait n'a pas lieu d'être ici.
    struct SkipMessageBoxShow : QObject
    {
        bool eventFilter(QObject *o, QEvent *e) override
        {
            return e->type() == QEvent::Show && qobject_cast<QMessageBox *>(o);
        }
    } skipShow;
    if (QGuiApplication::platformName() == QLatin1String("offscreen"))
        app.installEventFilter(&skipShow);
#endif
    TestMainWindow test;
    const int result = QTest::qExec(&test, argc, argv);
#ifdef Q_OS_WIN
    // Sous Windows, le dossier de données ne suit pas HOME : celui de ce test est retiré
    QDir(QStandardPaths::writableLocation(QStandardPaths::AppDataLocation)).removeRecursively();
#endif
    return result;
}

#include "tst_mainwindow.moc"
