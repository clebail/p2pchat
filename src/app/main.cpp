#include "groupstore.h"
#include "keystore.h"
#include "language.h"
#include "mainwindow.h"
#include "markup.h"
#include "package.h"
#include "singleinstance.h"
#include "terminalclient.h"
#include "vault.h"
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

// p2pchat --check-app <fichier.p2papp> : vérifie un paquet d'application et le décrit (cf. Apps::Package)
int checkApp(const char *path)
{
    QTextStream out(stdout), err(stderr);
    QFile f(QString::fromLocal8Bit(path));
    QString error;
    const std::optional<Apps::Package> p =
        f.open(QIODevice::ReadOnly) ? Apps::Package::fromArchive(f.read(Apps::Package::MaxArchiveBytes + 1), &error)
                                    : std::nullopt;
    if (!p) {
        err << QObject::tr("Paquet refusé : %1").arg(error.isEmpty() ? f.errorString() : error) << Qt::endl;
        return 1;
    }
    out << p->icon << ' ' << p->name << " (" << p->id << ", version " << p->version << ", " << p->kind << ")\n"
        << p->description << "\n"
        << QObject::tr("Empreinte : %1").arg(p->fingerprint) << "\n"
        << QObject::tr("Auteur : %1").arg(QString::fromLatin1(p->author.toHex())) << "\n"
        << QObject::tr("Taille : %1 octets").arg(p->size) << Qt::endl;
    return 0;
}

// p2pchat --pack-app <dossier> <fichier.p2papp> : empaquette une application (manifest.json, app.js, assets/), signé par
// notre clé de personne (celle de nos postes liés) : l'identité du profil, coffre ouvert
int packApp(QSettings &settings, const char *dir, const char *path)
{
    QTextStream out(stdout), err(stderr);
    if (!openVault(settings))
        return 1;
    GroupStore group(settings);
    if (group.personSeed().size() != 32) {
        err << QObject::tr("Pas d'identité à signer : lancez d'abord P2P Chat une fois (ou ce poste a été délié).")
            << Qt::endl;
        return 1;
    }
    QString error;
    const QMap<QString, QByteArray> files = Apps::Package::filesOf(QString::fromLocal8Bit(dir), &error);
    const QByteArray archive = files.isEmpty() ? QByteArray() : Apps::Package::pack(files, group.personSeed(), &error);
    if (archive.isEmpty()) {
        err << QObject::tr("Paquet impossible : %1").arg(error) << Qt::endl;
        return 1;
    }
    QFile f(QString::fromLocal8Bit(path));
    if (!f.open(QIODevice::WriteOnly) || f.write(archive) != archive.size()) {
        err << QObject::tr("Écriture impossible : %1").arg(f.errorString()) << Qt::endl;
        return 1;
    }
    out << QObject::tr("Paquet écrit : %1").arg(f.fileName()) << "\n"
        << QObject::tr("Empreinte : %1").arg(Apps::Package::fingerprintOf(files)) << Qt::endl;
    return 0;
}

} // namespace

int main(int argc, char *argv[])
{
    // Fenêtre de console partagée : simple relais terminal <-> P2P Chat, sans interface graphique
    if (argc >= 3 && std::strcmp(argv[1], "--terminal") == 0)
        return runTerminalClient(argv[2], argc >= 4 ? argv[3] : nullptr, argc >= 5 ? argv[4] : nullptr);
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
    // Paquets d'application en ligne de commande (dans la langue de l'application ; sans créer de profil)
    const bool checking = argc >= 3 && std::strcmp(argv[1], "--check-app") == 0;
    const bool packing = argc >= 4 && std::strcmp(argv[1], "--pack-app") == 0;
    if (checking || packing) {
        Language::apply(Language::resolve(Language::setting(settings), QLocale::system().uiLanguages()));
        if (checking)
            return checkApp(argv[2]);
        if (!QFileInfo::exists(settings.fileName())) {
            QTextStream(stderr) << QObject::tr("Pas de profil : lancez d'abord P2P Chat une fois.") << Qt::endl;
            return 1;
        }
        return packApp(settings, argv[2], argv[3]);
    }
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
