#include "groupstore.h"
#include "keystore.h"
#include "language.h"
#include "mainwindow.h"
#include "singleinstance.h"
#include "terminalclient.h"
#include "vault.h"

#include <QApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QIcon>
#include <QInputDialog>
#include <QLocale>
#include <QMessageBox>
#include <QPushButton>
#include <QSettings>
#include <QStandardPaths>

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

    // Une seule instance : sinon, on montre celle qui est déjà ouverte (peut-être dans la zone de notification)
    SingleInstance instance(QStandardPaths::writableLocation(QStandardPaths::AppDataLocation));
    if (!instance.acquire()) {
        if (!instance.activateRunning())
            QMessageBox::information(nullptr, "P2P Chat", QObject::tr("P2P Chat est déjà ouvert."));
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
