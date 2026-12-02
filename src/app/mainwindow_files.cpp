// Images et fichiers joints : choisis, collés ou déposés sur la fenêtre (cf. attachment.h), puis ouverts ou
// enregistrés à la réception (cf. filestore.h)
#include "composer.h"
#include "filestore.h"
#include "appinstall.h"
#include "groupnode.h"
#include "library.h"
#include "mainwindow.h"
#include "conversation.h"

#include <QDesktopServices>
#include <QDir>
#include <QDragEnterEvent>
#include <QDropEvent>
#include <QFile>
#include <QFileDialog>
#include <QFileIconProvider>
#include <QFileInfo>
#include <QLabel>
#include <QMessageBox>
#include <QMimeData>
#include <QStandardPaths>
#include <QUrl>
#include <QDateTime>

#if defined(Q_OS_WIN)
#  ifndef NOMINMAX
#    define NOMINMAX
#  endif
#  include <windows.h>
#elif defined(Q_OS_MACOS)
#  include <sys/xattr.h>
#endif
#ifdef Q_OS_UNIX
#  include <unistd.h>
#endif

// ---------------------------------------------------------------- Images

void MainWindow::chooseAttachment()
{
    const QString dir = QStandardPaths::writableLocation(QStandardPaths::HomeLocation);
    const QString path = QFileDialog::getOpenFileName(this, tr("Joindre une image ou un fichier"), dir,
                                                      tr("Tous les fichiers (*)") + ";;" + Attachment::fileDialogFilter());
    if (!path.isEmpty())
        attachPath(path);
}

void MainWindow::attachPath(const QString &path)
{
    // Une image reste une image (réduite, affichée dans la bulle) ; tout le reste devient un fichier joint
    if (Attachment::isImageFile(path)) {
        const Attachment::Prepared prepared = Attachment::prepareFile(path);
        if (!prepared.data.isEmpty()) {
            attachPrepared(prepared);
            return;
        }
    }
    const QFileInfo info(path);
    QString problem;
    if (!info.isFile())
        problem = tr("fichier introuvable");
    else if (info.size() == 0)
        problem = tr("fichier vide");
    else if (info.size() > Files::MaxFileBytes)
        problem = tr("fichier trop volumineux (%1, %2 au plus)")
                      .arg(Files::formatSize(info.size()), Files::formatSize(Files::MaxFileBytes));
    if (!problem.isEmpty()) {
        QMessageBox::warning(this, tr("Joindre un fichier"), tr("Impossible de joindre ce fichier : %1.").arg(problem));
        return;
    }
    m_pendingImage.clear();
    m_pendingFile = path;
    m_imagePreview->setPixmap(QFileIconProvider().icon(info).pixmap(40, 40));
    m_imageInfo->setText(tr("<b>%1</b> · %2<br><span style='color:#5f6368'>%3</span>")
                             .arg(Files::sanitizeName(info.fileName()).toHtmlEscaped(), Files::formatSize(info.size()),
                                  info.size() > Files::AutoDownloadBytes
                                      ? tr("Les autres le téléchargeront s'ils le souhaitent")
                                      : tr("Ajoutez une légende si vous voulez, puis Entrée")));
    m_imageBar->setVisible(true);
    m_input->setFocus();
}

bool MainWindow::attachFromMime(const QMimeData *mime)
{
    if (!mime || !m_input->isEnabled())
        return false;
    // Fichier (gestionnaire de fichiers) : on relit le fichier pour garder la qualité, l'orientation et
    // l'animation d'un GIF
    for (const QUrl &url : mime->urls()) {
        if (url.isLocalFile() && QFileInfo(url.toLocalFile()).isFile()) {
            attachPath(url.toLocalFile());
            return true;
        }
    }
    // Image copiée depuis un navigateur ou une capture d'écran (toujours fixe)
    if (mime->hasImage()) {
        attachPrepared(Attachment::prepareImage(qvariant_cast<QImage>(mime->imageData())));
        return true;
    }
    return false;
}

void MainWindow::attachPrepared(const Attachment::Prepared &prepared)
{
    if (prepared.data.isEmpty()) {
        QMessageBox::warning(this, tr("Joindre une image"),
                             tr("Impossible de joindre cette image%1.")
                                 .arg(prepared.error.isEmpty() ? QString() : " : " + prepared.error));
        return;
    }
    m_pendingImage = prepared.data;
    m_pendingFile.clear();
    m_imagePreview->setPixmap(QPixmap::fromImage(
        prepared.preview.scaled(m_imagePreview->size(), Qt::KeepAspectRatio, Qt::SmoothTransformation)));
    const QString kind = prepared.animated ? tr("GIF animé") : tr("Image");
    QString hint = tr("Ajoutez une légende si vous voulez, puis Entrée");
    if (prepared.frozen) // trop lourd pour partir tel quel
        hint = tr("<span style='color:#b06000'>GIF trop lourd (%1 Ko, %2 Ko au plus) : il sera envoyé figé</span>")
                   .arg((prepared.sourceBytes + 1023) / 1024)
                   .arg(Attachment::MaxBytes / 1024);
    else
        hint = QStringLiteral("<span style='color:#5f6368'>%1</span>").arg(hint);
    m_imageInfo->setText(tr("<b>%1</b> · %2 × %3 · %4 Ko<br>%5")
                             .arg(kind)
                             .arg(prepared.preview.width())
                             .arg(prepared.preview.height())
                             .arg((prepared.data.size() + 1023) / 1024)
                             .arg(hint));
    m_imageBar->setVisible(true);
    m_input->setFocus();
}

void MainWindow::cancelImage()
{
    m_pendingImage.clear();
    m_pendingFile.clear();
    m_imagePreview->clear();
    m_imageBar->setVisible(false);
}

void MainWindow::dragEnterEvent(QDragEnterEvent *event)
{
    const QMimeData *mime = event->mimeData();
    bool usable = mime->hasImage();
    for (const QUrl &url : mime->urls())
        usable = usable || (url.isLocalFile() && QFileInfo(url.toLocalFile()).isFile());
    if (usable && m_input->isEnabled())
        event->acceptProposedAction();
}

void MainWindow::dropEvent(QDropEvent *event)
{
    if (attachFromMime(event->mimeData()))
        event->acceptProposedAction();
}

// ---------------------------------------------------------------- Fichiers joints

namespace {

// Dossier à nous seuls : créé au besoin, et refusé s'il appartient à un autre ou que d'autres peuvent y accéder
bool makePrivateDir(const QString &path)
{
    QDir().mkpath(path);
    QFile::setPermissions(path, QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner);
    const QFileInfo info(path);
    if (!info.isDir() || info.isSymLink())
        return false;
#ifdef Q_OS_UNIX
    constexpr auto Others = QFile::ReadGroup | QFile::WriteGroup | QFile::ExeGroup | QFile::ReadOther
                            | QFile::WriteOther | QFile::ExeOther;
    return info.ownerId() == ::getuid() && !(info.permissions() & Others);
#else
    return true;
#endif
}

// Marque « téléchargé d'Internet » : le système avertit ou protège à l'ouverture (Windows : SmartScreen, mode
// protégé d'Office ; macOS : Gatekeeper)
void markFromInternet(const QString &path)
{
#if defined(Q_OS_WIN)
    const std::wstring stream = QDir::toNativeSeparators(path).toStdWString() + L":Zone.Identifier";
    const HANDLE h = ::CreateFileW(stream.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL,
                                   nullptr);
    if (h != INVALID_HANDLE_VALUE) {
        const char zone[] = "[ZoneTransfer]\r\nZoneId=3\r\n";
        DWORD written = 0;
        ::WriteFile(h, zone, DWORD(sizeof(zone) - 1), &written, nullptr);
        ::CloseHandle(h);
    }
#elif defined(Q_OS_MACOS)
    const QByteArray value = QStringLiteral("0081;%1;P2P Chat;")
                                 .arg(QDateTime::currentSecsSinceEpoch(), 8, 16, QLatin1Char('0'))
                                 .toLatin1();
    ::setxattr(QFile::encodeName(path).constData(), "com.apple.quarantine", value.constData(), size_t(value.size()), 0,
               0);
#else
    Q_UNUSED(path) // pas d'équivalent répandu sous Linux
#endif
}

} // namespace

void MainWindow::openFile(const QString &fileId)
{
    const auto info = m_node->files().info(fileId);
    if (!info || !m_node->files().has(fileId))
        return;
    // Une application reçue : proposée à l'installation (vérifié, montré), jamais confié au système
    if (QFileInfo(info->name).suffix().compare(QLatin1String("p2papp"), Qt::CaseInsensitive) == 0) {
        QByteArray archive;
        for (int i = 0; i < info->chunkCount() && archive.size() <= Apps::Package::MaxBytes * 2; ++i)
            archive += m_node->files().readChunk(fileId, i);
        installApp(archive);
        return;
    }
    if (Files::isRisky(info->name)
        && QMessageBox::warning(this, tr("Ouvrir le fichier"),
                                tr("<p><b>%1</b> n'est pas une image, un document ou un média courant : ce peut "
                                   "être un programme, un script ou un raccourci.</p>"
                                   "<p>L'ouvrir peut exécuter du code sur cet ordinateur, avec vos droits, ou "
                                   "se connecter ailleurs sans passer par Tor. Ne le faites que si vous savez "
                                   "d'où il vient.</p>")
                                    .arg(info->name.toHtmlEscaped()),
                                QMessageBox::Open | QMessageBox::Cancel, QMessageBox::Cancel)
               != QMessageBox::Open)
        return;
    // Le magasin range les fichiers sous un autre nom, chiffrés : on l'ouvre sous son vrai nom, depuis une copie en
    // clair dans le dossier d'exécution de l'utilisateur (Linux : /run/user/<uid>, en mémoire et vidé à la
    // déconnexion ; ailleurs, effacée au démarrage et à la fermeture, cf. clearOpenedFiles)
    const QString root = openedFilesDir();
    const QString dir = root + "/" + fileId.left(16);
    if (!makePrivateDir(root) || !makePrivateDir(dir)) {
        QMessageBox::warning(this, tr("Ouvrir le fichier"), tr("Impossible de préparer %1.").arg(info->name));
        return;
    }
    const QString named = dir + "/" + info->name;
    if (QFileInfo(named).size() != info->size) {
        QFile::remove(named);
        if (!m_node->files().exportTo(fileId, named)) {
            QMessageBox::warning(this, tr("Ouvrir le fichier"), tr("Impossible de préparer %1.").arg(info->name));
            return;
        }
        QFile::setPermissions(named, QFile::ReadOwner | QFile::WriteOwner);
        markFromInternet(named);
    }
    QDesktopServices::openUrl(QUrl::fromLocalFile(named));
}

void MainWindow::installApp(const QByteArray &archive)
{
    QString error;
    std::optional<Apps::Package> replaced;
    const std::optional<Apps::Package> p = m_library->check(archive, &error, &replaced);
    if (!p) {
        QMessageBox::warning(this, tr("Installer une application"), tr("Cette application ne peut pas être installée : %1.").arg(error));
        return;
    }
    if (!Conversation::canHost(*p)) { // une sorte que cette version ne connaît pas
        QMessageBox::warning(this, tr("Installer une application"),
                             tr("Cette application ne peut pas être installée : cette version de P2P Chat ne connaît pas "
                                "sa sorte (« %1 »).").arg(p->kind.left(20)));
        return;
    }
    AppInstallDialog dialog(*p, m_shown ? m_shown->personName(p->author) : QString(), replaced, this);
    if (dialog.exec() != QDialog::Accepted)
        return;
    if (!m_library->install(archive, &error))
        QMessageBox::warning(this, tr("Installer une application"), tr("Cette application ne peut pas être installée : %1.").arg(error));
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
        QMessageBox::warning(this, tr("Installer une application"), tr("Impossible de lire %1.").arg(path));
        return;
    }
    installApp(f.read(Apps::Package::MaxBytes * 2));
}

void MainWindow::shareApp(const QString &id)
{
    // Joint comme n'importe quel fichier (transfert vérifié par morceaux, depuis plusieurs membres), depuis une copie
    // dans notre dossier privé
    const QByteArray archive = m_library->archive(id);
    const QString dir = openedFilesDir() + QStringLiteral("/shared-apps");
    if (archive.isEmpty() || !makePrivateDir(openedFilesDir()) || !makePrivateDir(dir)) {
        QMessageBox::warning(this, tr("Partager une application"), tr("Impossible de préparer le fichier de l'application."));
        return;
    }
    QFile f(dir + QLatin1Char('/') + id + QStringLiteral(".p2papp"));
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate) || f.write(archive) != archive.size()) {
        QMessageBox::warning(this, tr("Partager une application"), tr("Impossible de préparer le fichier de l'application."));
        return;
    }
    f.close();
    attachPath(f.fileName());
}

void MainWindow::showInstalledApps()
{
    InstalledAppsDialog dialog(
        *m_library, [this] { installAppFromFile(); },
        [this](const QString &id) {
            if (m_input->isEnabled())
                shareApp(id);
            else
                QMessageBox::information(this, tr("Partager une application"),
                                         tr("Ouvrez d'abord la conversation où le partager."));
        },
        this);
    dialog.exec();
}

void MainWindow::saveFileAs(const QString &fileId)
{
    const auto info = m_node->files().info(fileId);
    if (!info || !m_node->files().has(fileId))
        return;
    const QString dir = QStandardPaths::writableLocation(QStandardPaths::DownloadLocation);
    const QString path = QFileDialog::getSaveFileName(this, tr("Enregistrer le fichier"), dir + "/" + info->name);
    if (path.isEmpty())
        return;
    // Le dialogue a déjà demandé confirmation pour remplacer un fichier existant
    if (!m_node->files().exportTo(fileId, path))
        QMessageBox::warning(this, tr("Enregistrer le fichier"), tr("Impossible d'enregistrer %1.").arg(path));
    else
        markFromInternet(path);
}

QString MainWindow::openedFilesDir()
{
    // Jamais un dossier temporaire commun à tous (/tmp) : à défaut du dossier d'exécution de l'utilisateur, notre
    // dossier de données
    const QString runtime = QStandardPaths::writableLocation(QStandardPaths::RuntimeLocation);
    if (!runtime.isEmpty())
        return runtime + "/p2pchat-ouverts";
    return QStandardPaths::writableLocation(QStandardPaths::AppDataLocation) + "/ouverts";
}

void MainWindow::clearOpenedFiles()
{
    // Un fichier encore ouvert par une autre application peut résister (Windows) : il sera effacé la fois suivante
    QDir(openedFilesDir()).removeRecursively();
}
