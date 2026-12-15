// Applications (jeux en paquets, cf. APP_PLATFORM.md) : installées depuis un fichier ou une conversation, partagées,
// et le bandeau des apps que d'autres membres utilisent (cf. appsharing.h)
#include "mainwindow.h"

#include "appinstall.h"
#include "appsharing.h"
#include "composer.h"
#include "conversation.h"
#include "filestore.h"
#include "groupnode.h"
#include "library.h"
#include "plainbox.h"

#include <QFile>
#include <QFileDialog>
#include <QLabel>
#include <QPushButton>
#include <QStandardPaths>

void MainWindow::installApp(const QByteArray &archive)
{
    QString error;
    std::optional<Apps::Package> replaced;
    const std::optional<Apps::Package> p = m_library->check(archive, &error, &replaced);
    if (!p) {
        PlainBox::warning(this, tr("Installer une application"), tr("Cette application ne peut pas être installée : %1.").arg(error));
        return;
    }
    QStringList others;
    if (m_shown)
        for (const QByteArray &key : m_shown->appSharing().otherAuthors(*p)) {
            const QString name = m_shown->personName(key);
            others << (name.isEmpty() ? tr("quelqu'un d'inconnu") : name);
        }
    AppInstallDialog dialog(*p, m_shown ? m_shown->personName(p->author) : QString(), replaced, others, this);
    if (dialog.exec() != QDialog::Accepted)
        return;
    if (!m_library->install(archive, &error))
        PlainBox::warning(this, tr("Installer une application"), tr("Cette application ne peut pas être installée : %1.").arg(error));
}

void MainWindow::installAppFromFile()
{
    const QString path = QFileDialog::getOpenFileName(this, tr("Installer une application"),
                                                      QStandardPaths::writableLocation(QStandardPaths::DownloadLocation),
                                                      tr("Applications P2P Chat (*.p2papp)"));
    if (path.isEmpty())
        return;
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) {
        PlainBox::warning(this, tr("Installer une application"), tr("Impossible de lire %1.").arg(path));
        return;
    }
    installApp(f.read(Apps::Package::MaxArchiveBytes + 1)); // plus : refusé
}

QString MainWindow::appFile(const QString &id)
{
    // Joint comme n'importe quel fichier (transfert vérifié par morceaux, depuis plusieurs membres), depuis une copie
    // dans notre dossier privé
    const QByteArray archive = m_library->archive(id);
    const QString dir = openedFilesDir() + QStringLiteral("/shared-apps");
    if (archive.isEmpty() || !Files::makePrivateDir(openedFilesDir()) || !Files::makePrivateDir(dir))
        return {};
    QFile f(dir + QLatin1Char('/') + id + QStringLiteral(".p2papp"));
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate) || f.write(archive) != archive.size())
        return {};
    return f.fileName();
}

void MainWindow::shareApp(const QString &id)
{
    const QString path = appFile(id);
    if (path.isEmpty()) {
        PlainBox::warning(this, tr("Partager une application"), tr("Impossible de préparer le fichier de l'application."));
        return;
    }
    attachPath(path);
}

// Une demande d'app à laquelle nous savons répondre (cf. appsharing.h) : son fichier, joint à la conversation sans
// rien demander (elle y est déjà utilisée)
AppSharing::File MainWindow::appToShare(const QString &app)
{
    const std::optional<Apps::Package> p = m_library->find(app);
    if (!p)
        return {};
    return {appFile(app), tr("%1 %2, demandée dans la conversation").arg(p->icon, p->name).trimmed()};
}

// Le bandeau des apps que d'autres utilisent et que nous n'avons pas : la plus récente, et ce qu'on peut en faire
void MainWindow::updateAppBar()
{
    // L'état vient d'AppSharing (cf. AppSharing::bar) : ici, seulement les noms et les textes
    const AppSharing::Bar bar = m_shown ? m_shown->appSharing().bar() : AppSharing::Bar();
    m_appBar->setVisible(bar.state != AppSharing::Bar::Hidden);
    if (bar.state == AppSharing::Bar::Hidden)
        return;
    QHash<QString, QString> names;
    for (const auto &[player, nick] : m_shown->otherPlayers())
        names.insert(player, nick);
    const QString who = bar.players.isEmpty() ? tr("Un membre") : names.value(bar.players.first(), tr("Un membre"));
    const int others = int(bar.players.size()) - 1;
    const QString name = bar.name.isEmpty() ? QStringLiteral("« %1 »").arg(bar.app) : bar.name;
    m_appBar->setProperty("app", bar.app);
    m_appBar->setProperty("version", bar.version);
    m_appButton->setVisible(true);
    m_appButton->setEnabled(true);
    switch (bar.state) {
    case AppSharing::Bar::Ready:
        m_appLabel->setText(tr("📦 %1 est arrivée : installez-la pour l'utiliser avec les autres membres.").arg(name));
        m_appButton->setText(tr("Installer…"));
        break;
    case AppSharing::Bar::Arriving:
        m_appLabel->setText(tr("📦 %1 arrive : un membre l'a jointe à la conversation.").arg(name));
        m_appButton->setText(tr("Téléchargement…"));
        m_appButton->setEnabled(false);
        break;
    case AppSharing::Bar::Requested:
        m_appLabel->setText(tr("📦 %1 demandée : un membre qui l'a la joindra à la conversation dès qu'il sera en ligne.")
                                .arg(name));
        m_appButton->setVisible(false);
        break;
    default:
        // Pas de %n : le français s'affiche tel qu'écrit ici, « (s) » compris
        m_appLabel->setText(others > 1 ? tr("📦 %1 et %2 autres membres utilisent %3, une app que vous n'avez pas.")
                                             .arg(who, QString::number(others), name)
                            : others == 1 ? tr("📦 %1 et un autre membre utilisent %2, une app que vous n'avez pas.")
                                                .arg(who, name)
                                          : tr("📦 %1 utilise %2, une app que vous n'avez pas.").arg(who, name));
        m_appButton->setText(tr("Demander l'app"));
    }
}

void MainWindow::appBarClicked()
{
    if (!m_shown)
        return;
    const QString app = m_appBar->property("app").toString(), version = m_appBar->property("version").toString();
    const QByteArray archive = m_shown->appSharing().offeredArchive(app, version);
    if (!archive.isEmpty())
        installApp(archive); // fenêtre habituelle : auteur, empreinte, bac à sable
    else if (!m_shown->appSharing().request(app, version))
        PlainBox::information(this, tr("Demander l'app"), tr("Pas de réseau pour l'instant : réessayez plus tard."));
    updateAppBar();
}

void MainWindow::dismissApp()
{
    if (m_shown)
        m_shown->appSharing().dismiss(m_appBar->property("app").toString(), m_appBar->property("version").toString());
    updateAppBar();
}

// Une offre pour une app que nous avons demandée : son fichier téléchargé sans attendre (même au-delà de la taille
// téléchargée d'office)
void MainWindow::fetchOfferedApps(Conversation *c)
{
    for (const AppSharing::Missing &m : c->appSharing().missing())
        if (m.requested && !m.fileId.isEmpty() && !c->node().files().has(m.fileId))
            c->node().download(m.fileId); // rien tant que son message n'est pas arrivé ; déjà en cours : rien
}

void MainWindow::showInstalledApps()
{
    InstalledAppsDialog dialog(
        *m_library, [this] { installAppFromFile(); },
        [this](const QString &id) {
            if (m_input->isEnabled())
                shareApp(id);
            else
                PlainBox::information(this, tr("Partager une application"),
                                      tr("Ouvrez d'abord la conversation où le partager."));
        },
        this);
    dialog.exec();
}
