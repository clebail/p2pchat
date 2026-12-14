#include "browserhost.h"
#include "groupstore.h"
#include "keystore.h"
#include "language.h"
#include "mainwindow.h"
#include "markup.h"
#include "packagetool.h"
#include "singleinstance.h"
#include "terminalclient.h"
#include "vault.h"
#include "phone.h"
#include "plainbox.h"

#include <QApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QFont>
#include <QFontInfo>
#include <QIcon>
#include <QInputDialog>
#include <QLocale>
#include <QMessageBox>
#include <QPushButton>
#include <QSettings>
#include <QStandardPaths>

#include <QTextStream>

#include <cstring>

namespace {

// Coffre de la configuration (cf. vault.h) : clé du trousseau, secrets chiffrés. false : quitter.
bool openVault(QSettings &settings)
{
    const std::unique_ptr<KeyStore> store = KeyStore::system(settings.fileName());
    for (;;) {
        QString error;
        const Vault::Status status = Vault::open(settings, store.get(), &GroupStore::sealPrivate, &error);
        if (status == Vault::Ready)
            return true;
        if (status == Vault::Unavailable) {
            // Prévenu une fois ; le coffre sera de nouveau essayé à chaque lancement
            if (!settings.value("vault/unavailableNotice").toBool()) {
                settings.setValue("vault/unavailableNotice", true);
                QMessageBox::information(
                    nullptr, "P2P Chat",
                    QObject::tr("<p>Le trousseau du système n'est pas disponible (%1).</p><p>Le secret de vos "
                                "conversations et votre identité restent en clair dans la configuration, protégés "
                                "par les droits du fichier. Ils seront chiffrés dès qu'un trousseau sera "
                                "disponible.</p>")
                        .arg(error.toHtmlEscaped()));
            }
            return true;
        }
        // Configuration chiffrée, clé introuvable : surtout ne rien recréer
        QMessageBox box(QMessageBox::Critical, "P2P Chat",
                        QObject::tr("<p>La configuration de P2P Chat est chiffrée, mais le trousseau du système ne "
                                    "fournit pas sa clé :<br><b>%1</b></p><p>Sans elle, votre identité et vos "
                                    "conversations sont illisibles. Déverrouillez le trousseau, puis réessayez.</p>")
                            .arg(error.toHtmlEscaped()));
        QPushButton *retry = box.addButton(QObject::tr("Réessayer"), QMessageBox::AcceptRole);
        box.addButton(QObject::tr("Quitter"), QMessageBox::RejectRole);
        box.exec();
        if (box.clickedButton() != retry)
            return false;
    }
}

// p2pchat --check-app <fichier> | --pack-app <dossier> <fichier> (cf. Apps::PackageTool), sans interface ni profil
// créé : dans la langue de l'application, la clé de personne lue dans le coffre s'il s'ouvre sans rien demander
int runPackageTool(int argc, char *argv[])
{
    QCoreApplication app(argc, argv);
    QCoreApplication::setOrganizationName("p2pchat");
    QCoreApplication::setApplicationName("p2pchat");
    QSettings::setDefaultFormat(QSettings::IniFormat);
    QSettings settings;
    Language::apply(Language::resolve(Language::setting(settings), QLocale::system().uiLanguages()));
    QTextStream out(stdout), err(stderr);
    if (std::strcmp(argv[1], "--check-app") == 0)
        return Apps::PackageTool::check(QString::fromLocal8Bit(argv[2]), out, err);
    if (!QFileInfo::exists(settings.fileName())) {
        err << QCoreApplication::translate("PackageTool", "Pas de profil : lancez d'abord P2P Chat une fois.")
            << Qt::endl;
        return 1;
    }
    const std::unique_ptr<KeyStore> store = KeyStore::system(settings.fileName());
    QString error;
    if (Vault::open(settings, store.get(), &GroupStore::sealPrivate, &error) == Vault::Locked) {
        err << QCoreApplication::translate("PackageTool", "Configuration illisible : %1").arg(error) << Qt::endl;
        return 1;
    }
    return Apps::PackageTool::pack(QString::fromLocal8Bit(argv[2]), QString::fromLocal8Bit(argv[3]),
                                   GroupStore(settings).personSeed(), out, err);
}

} // namespace

int main(int argc, char *argv[])
{
    // Lancé par le navigateur pour son extension (mots de passe) : relais, sans interface (cf. browserhost.h)
    if (Passwords::BrowserHost::isHostCall(argc, argv))
        return Passwords::BrowserHost::run(argc, argv);
    // Fenêtre de console partagée : simple relais terminal <-> P2P Chat, sans interface graphique
    if (argc >= 3 && std::strcmp(argv[1], "--terminal") == 0)
        return runTerminalClient(argv[2], argc >= 4 ? argv[3] : nullptr, argc >= 5 ? argv[4] : nullptr);
    if ((argc >= 3 && std::strcmp(argv[1], "--check-app") == 0) ||
        (argc >= 4 && std::strcmp(argv[1], "--pack-app") == 0))
        return runPackageTool(argc, argv);
    QApplication app(argc, argv);
    QApplication::setOrganizationName("p2pchat");
    QApplication::setApplicationName("p2pchat");
    QApplication::setApplicationDisplayName("P2P Chat");
    QGuiApplication::setDesktopFileName("p2pchat"); // Linux : associe la fenêtre au .desktop (icône)
    QApplication::setWindowIcon(QIcon(":/icons/p2pchat.png"));
#if (defined(Q_OS_LINUX) || defined(Q_OS_FREEBSD)) && QT_VERSION < QT_VERSION_CHECK(6, 0, 0)
    // Émojis dans les libellés, menus et jeux : Qt 5 ne se rabat pas toujours de lui-même sur une police d'émojis en
    // couleur (carrés vides). Substitution plutôt que QFont::setFamilies, que les feuilles de style de Qt 5 oublient.
    // La police réelle d'abord : la famille de l'application est souvent un alias (« Sans Serif ») que Qt 6 tient pour
    // introuvable, et la police d'émojis seule passerait devant (espaces de 13 pixels au lieu de 3, tout s'élargit).
    // Qt 6 n'en a pas besoin : il trouve la police d'émojis tout seul.
    if (!Markup::emojiFontFamily().isEmpty())
        QFont::insertSubstitutions(QApplication::font().family(),
                                   {QFontInfo(QApplication::font()).family(), Markup::emojiFontFamily()});
#endif
    QSettings::setDefaultFormat(QSettings::IniFormat); // même format sur Linux, macOS et Windows
    QSettings settings;
    // Premier lancement : le fichier est créé ici, lisible par nous seuls, avant d'y écrire quoi que ce soit (les
    // écritures suivantes gardent ses droits)
    if (!QFileInfo::exists(settings.fileName())) {
        QDir().mkpath(QFileInfo(settings.fileName()).absolutePath());
        QFile f(settings.fileName());
        if (f.open(QIODevice::WriteOnly))
            f.close();
        QFile::setPermissions(settings.fileName(), QFile::ReadOwner | QFile::WriteOwner);
    }
    Language::apply(Language::resolve(Language::setting(settings), QLocale::system().uiLanguages()));
    Phone::install(); // dialogues à la taille de l'écran, dès le premier (pseudo, trousseau)

    // Une seule instance : sinon, on montre celle qui est déjà ouverte (peut-être dans la zone de notification)
    SingleInstance instance(QStandardPaths::writableLocation(QStandardPaths::AppDataLocation));
    if (!instance.acquire()) {
        if (!instance.activateRunning())
            PlainBox::information(nullptr, "P2P Chat", QObject::tr("P2P Chat est déjà ouvert."));
        return 0;
    }
    if (!openVault(settings))
        return 0;

    GroupStore group(settings);
    while (group.nickname().isEmpty()) {
        bool ok = false;
        const QString n = QInputDialog::getText(nullptr, "P2P Chat", QObject::tr("Choisissez votre pseudo :"),
                                                QLineEdit::Normal, {}, &ok).trimmed();
        if (!ok)
            return 0;
        group.setNickname(n);
    }
    settings.sync();

    MainWindow::clearOpenedFiles(); // restes d'une session interrompue
    MainWindow w;
    QObject::connect(&instance, &SingleInstance::activationRequested, &w, &MainWindow::showAndRaise);
    w.show();
    const int status = app.exec();
    MainWindow::clearOpenedFiles();
    return status;
}
