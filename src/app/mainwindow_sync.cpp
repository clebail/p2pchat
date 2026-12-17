// Synchronisation entre nos postes liés (cf. devicesync.h) : groupe caché de nos postes, et ce que la
// synchronisation demande à la fenêtre (DeviceSync::Hooks)
#include "composer.h"
#include "conversation.h"
#include "devicesync.h"
#include "folderdialog.h"
#include "groupnode.h"
#include "groupstore.h"
#include "mainwindow.h"
#include "passworddialog.h"
#include "plainbox.h"
#include "spellchecker.h"
#include "switchboard.h"
#include "touchmode.h"
#include "vault.h"

#include <QClipboard>
#include <QCoreApplication>
#include <QDateTime>
#include <QDesktopServices>
#include <QDialogButtonBox>
#include <QDir>
#include <QFile>
#include <QGuiApplication>
#include <QLabel>
#include <QMessageBox>
#include <QPushButton>
#include <QTimer>
#include <QUrl>
#include <QVBoxLayout>

void MainWindow::setupDeviceSync()
{
    m_selfStore = std::make_unique<GroupStore>(m_settings, QStringLiteral("self"));
    const QString dir = dataDir() + "/self";
    QDir().mkpath(dir);
    QFile::setPermissions(dir, QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner);
    m_selfNode = std::make_unique<GroupNode>(*m_selfStore, dir + "/history.jsonl");
    m_selfNode->setFilesDir(dir + "/fichiers");
    m_selfNode->setDialer([this](const QString &onion) { return dialTor(onion); });
    m_board->add(m_selfNode.get());
    DeviceSync::Hooks &hooks = *this; // base privée : convertie ici
    m_sync = std::make_unique<DeviceSync::Engine>(*m_selfStore, *m_selfNode, hooks);
    connect(m_selfNode.get(), &GroupNode::unlinked, this, &MainWindow::onUnlinked, Qt::QueuedConnection);
    connect(m_sync.get(), &DeviceSync::Engine::conversationJoined, this, [this](const QString &groupId) {
        if (Conversation *c = conversationByGroup(groupId))
            c->appendSystem(tr("Conversation rejointe depuis un autre de vos postes."));
    });
    m_syncCheck = new QTimer(this);
    m_syncCheck->setSingleShot(true);
    m_syncCheck->setInterval(2000);
    connect(m_syncCheck, &QTimer::timeout, this, [this] { m_sync->checkJoined(); });
    m_syncPublish = new QTimer(this);
    m_syncPublish->setSingleShot(true);
    m_syncPublish->setInterval(1500);
    connect(m_syncPublish, &QTimer::timeout, this, [this] { m_sync->publish(); });

    // Mots de passe : le coffre personnel par le groupe caché de nos postes, celui d'une conversation entre ses
    // membres
    m_pwDirectory = std::make_unique<Passwords::DeviceDirectory>(
        *m_selfStore, [this] { return deviceOnion(); },
        [this](const QString &groupId) -> const GroupStore * {
            const Conversation *c = conversationByGroup(groupId);
            return c ? &c->store() : nullptr;
        },
        [this] { return joinedGroups(); });
    m_passwords = std::make_unique<Passwords::Store>(dataDir() + "/passwords.json", *m_pwDirectory);
    m_pwSync = std::make_unique<Passwords::Sync>(*m_passwords, *m_selfStore, *m_selfNode);
    for (const auto &c : m_convs)
        setupPasswordSync(c.get());
    m_pwLock = new QTimer(this);
    m_pwLock->setSingleShot(true);
    m_pwLock->setInterval(Passwords::PasswordDialog::IdleLockMs);
    connect(m_pwLock, &QTimer::timeout, this, [this] {
        if (!m_pwDialog)
            m_passwords->lock();
    });
    setupBrowserBridge();
    setupFolderSync();
}

// ---------------------------------------------------------------- Dossiers synchronisés

void MainWindow::setupFolderSync()
{
#ifndef Q_OS_ANDROID // plus tard sur Android (choix des dossiers, accès aux fichiers)
    const QString onion = deviceOnion();
    if (m_folderSync || onion.isEmpty() || !m_selfNode)
        return;
    const Vault *vault = Vault::current();
    m_folderTransport = std::make_unique<FolderSync::NodeTransport>(*m_selfStore, *m_selfNode, onion);
    m_folderSync = std::make_unique<FolderSync::Engine>(dataDir() + "/folders",
                                                        vault ? vault->key("folders") : QByteArray(),
                                                        *m_folderTransport);
    m_folderTransport->attach(*m_folderSync);
    m_folderSync->setBackgroundScans(true); // un gros fichier relu ne fige pas la fenêtre
    m_folderSync->setWatching(true);
    // Un dossier proposé par un autre de nos postes : signalé une fois
    connect(m_folderSync.get(), &FolderSync::Engine::offersChanged, this, [this] {
        for (const FolderSync::Offer &o : m_folderSync->offers()) {
            const QString key = o.device + QLatin1Char('/') + o.folderId;
            if (m_folderOffersShown.contains(key))
                continue;
            m_folderOffersShown.insert(key);
            if (!m_folderDialog)
                showNotice(tr("Dossier proposé"),
                           tr("Un autre de vos postes vous propose de synchroniser le dossier « %1 ».\n\nPour "
                              "l'accepter : ⋮ → Mes postes → Dossiers synchronisés…")
                               .arg(o.label));
        }
    });
    // Au démarrage, peu après (ensuite : surveillés, et parcourus régulièrement par le moteur)
    QTimer::singleShot(5000, m_folderSync.get(), [this] {
        for (const FolderSync::Folder &f : m_folderSync->folders())
            if (!f.paused)
                m_folderSync->rescan(f.id);
    });
#endif
}

void MainWindow::showFolders()
{
    if (m_folderDialog) {
        m_folderDialog->raise();
        m_folderDialog->activateWindow();
        return;
    }
    if (!m_folderSync) {
        PlainBox::information(this, tr("Dossiers synchronisés"),
                              tr("Ce poste n'a pas encore d'adresse : attendez que Tor ait démarré."));
        return;
    }
    FolderSync::FolderDialog::Hooks hooks;
    hooks.devices = [this] { return m_selfStore->myDevices(); };
    hooks.deviceName = [](const QString &onion) { return tr("Poste %1…").arg(onion.left(8)); };
    hooks.online = [this](const QString &onion) { return m_selfNode->isConnected(onion); };
    m_folderDialog = new FolderSync::FolderDialog(*m_folderSync, hooks, this);
    m_folderDialog->setAttribute(Qt::WA_DeleteOnClose);
    m_folderDialog->show();
}

// ---------------------------------------------------------------- Extension de navigateur

void MainWindow::setupBrowserBridge()
{
#ifndef Q_OS_ANDROID
    Passwords::BrowserBridge::Hooks hooks;
    hooks.approve = [this](const QString &, std::function<void(bool)> done) { // toujours la nôtre (cf. BrowserBridge)
        showAndRaise();
        auto *box = new QMessageBox(QMessageBox::Question, tr("Mots de passe"),
                                    tr("L'extension P2P Chat de votre navigateur demande à remplir vos mots de "
                                       "passe.\n\nNe l'acceptez que si vous venez de cliquer sur « Associer » dans "
                                       "votre navigateur."),
                                    QMessageBox::Yes | QMessageBox::No, this);
        box->button(QMessageBox::Yes)->setText(tr("Accepter"));
        box->button(QMessageBox::No)->setText(tr("Refuser"));
        box->setDefaultButton(QMessageBox::No);
        box->setAttribute(Qt::WA_DeleteOnClose);
        connect(box, &QMessageBox::finished, this, [box, done](int) {
            done(box->clickedButton() == box->button(QMessageBox::Yes));
        });
        box->open();
    };
    hooks.showUnlock = [this] {
        showAndRaise();
        showPasswords();
    };
    hooks.vaultName = [this](const QString &vault) {
        if (vault == Passwords::personal())
            return tr("Personnel");
        const Conversation *c = conversationByGroup(vault);
        return c ? c->displayName() : QString();
    };
    m_browserBridge = new Passwords::BrowserBridge(*m_passwords, m_settings,
                                                   Passwords::BrowserHost::serverName(dataDir()), hooks, this);
    // Utilisé depuis le navigateur : le verrouillage pour inactivité attend
    connect(m_browserBridge, &Passwords::BrowserBridge::used, this, [this] {
        if (!m_pwDialog)
            m_pwLock->start();
    });
    // Déjà installée : déclarée de nouveau, l'application a pu changer de place
    if (m_settings.value("passwords/browserHost").toBool())
        Passwords::BrowserHost::install(QCoreApplication::applicationFilePath(), dataDir(), QDir::homePath());
#endif
}

void MainWindow::setupBrowserExtension()
{
    QString error;
    const QString folder = dataDir() + "/chrome-extension";
    const QStringList declared =
        Passwords::BrowserHost::install(QCoreApplication::applicationFilePath(), dataDir(), QDir::homePath(), &error);
    if (declared.isEmpty() || !Passwords::BrowserHost::extractExtension(folder, &error)) {
        PlainBox::warning(m_pwDialog ? static_cast<QWidget *>(m_pwDialog) : this, tr("Extension pour Chrome"),
                          tr("L'extension n'a pas pu être installée : %1").arg(error));
        return;
    }
    m_settings.setValue("passwords/browserHost", true);

    QDialog dlg(m_pwDialog ? static_cast<QWidget *>(m_pwDialog) : this);
    dlg.setWindowTitle(tr("Extension pour Chrome"));
    auto *lay = new QVBoxLayout(&dlg);
    auto *text = new QLabel(&dlg);
    text->setWordWrap(true);
    text->setTextFormat(Qt::RichText);
    text->setTextInteractionFlags(Qt::TextSelectableByMouse);
    text->setText(
        tr("<p>L'extension remplit vos identifiants dans Chrome (ou Chromium, Brave, Edge), depuis ce gestionnaire, "
           "tant que P2P Chat est ouvert et le coffre déverrouillé.</p>"
           "<p>P2P Chat est déclaré auprès du navigateur. Pour ajouter l'extension :</p><ol>"
           "<li>ouvrez <b>chrome://extensions</b> dans le navigateur ;</li>"
           "<li>activez le <b>mode développeur</b> (en haut à droite) ;</li>"
           "<li><b>Charger l'extension non empaquetée</b>, puis choisissez ce dossier :<br><tt>%1</tt></li>"
           "<li>épinglez son icône, cliquez dessus, puis <b>Associer</b> : P2P Chat vous demandera de confirmer."
           "</li></ol><p>Raccourci : <b>Ctrl+Maj+L</b> remplit la page quand le site a un seul identifiant.</p>")
            .arg(QDir::toNativeSeparators(folder).toHtmlEscaped()));
    lay->addWidget(text);
    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Close, &dlg);
    QPushButton *copyAddress = buttons->addButton(tr("Copier « chrome://extensions »"), QDialogButtonBox::ActionRole);
    QPushButton *copyFolder = buttons->addButton(tr("Copier le chemin du dossier"), QDialogButtonBox::ActionRole);
    QPushButton *openFolder = buttons->addButton(tr("Ouvrir le dossier"), QDialogButtonBox::ActionRole);
    QPushButton *forget = buttons->addButton(tr("Oublier les extensions associées"), QDialogButtonBox::ResetRole);
    connect(copyAddress, &QPushButton::clicked, &dlg, [] { QGuiApplication::clipboard()->setText("chrome://extensions"); });
    connect(copyFolder, &QPushButton::clicked, &dlg,
            [folder] { QGuiApplication::clipboard()->setText(QDir::toNativeSeparators(folder)); });
    connect(openFolder, &QPushButton::clicked, &dlg, [folder] { QDesktopServices::openUrl(QUrl::fromLocalFile(folder)); });
    connect(forget, &QPushButton::clicked, &dlg, [this, &dlg] {
        if (m_browserBridge)
            m_browserBridge->forget();
        PlainBox::information(&dlg, tr("Extension pour Chrome"),
                              tr("Les extensions associées devront l'être de nouveau."));
    });
    connect(buttons, &QDialogButtonBox::rejected, &dlg, &QDialog::reject);
    lay->addWidget(buttons);
    dlg.exec();
}

void MainWindow::setupPasswordSync(Conversation *c)
{
    if (m_passwords && !m_pwSyncs.contains(c))
        m_pwSyncs.insert(c, new Passwords::Sync(*m_passwords, c->node(), this));
}

QString MainWindow::deviceOnion() const
{
    return m_onion.isEmpty() ? QString::fromUtf8(GroupStore::readPrivate(m_settings, "passwords/device")) : m_onion;
}

void MainWindow::showPasswords()
{
    if (m_pwDialog) {
        m_pwDialog->raise();
        m_pwDialog->activateWindow();
        return;
    }
    m_pwLock->stop();
    m_pwDialog = new Passwords::PasswordDialog(*m_passwords, this);
    m_pwDialog->setAttribute(Qt::WA_DeleteOnClose);
    Passwords::PasswordDialog::Hooks hooks;
    hooks.vaultName = [this](const QString &groupId) {
        const Conversation *c = conversationByGroup(groupId);
        return c ? c->displayName() : QString();
    };
    // Pseudo du membre (le même dans toutes nos conversations) ; nos autres postes, d'après le groupe caché
    hooks.deviceName = [this](const QString &onion) {
        if (m_selfStore->isMyDevice(onion))
            return tr("votre autre poste");
        for (const auto &c : m_convs)
            if (c->store().isMember(onion))
                return c->memberNick(onion);
        return QString();
    };
    hooks.conversations = [this] {
        QList<QPair<QString, QString>> out;
        for (const auto &c : m_convs)
            if (const QString g = c->node().groupId(); c->store().inGroup() && !g.isEmpty())
                out << qMakePair(g, c->displayName());
        return out;
    };
#ifndef Q_OS_ANDROID
    hooks.browserExtension = [this] { setupBrowserExtension(); };
#endif
    m_pwDialog->setHooks(hooks);
    connect(m_pwDialog, &QDialog::finished, m_pwLock, qOverload<>(&QTimer::start));
    if (TouchMode::enabled())
        m_pwDialog->setWindowState(m_pwDialog->windowState() | Qt::WindowMaximized); // téléphone : tout l'écran
    m_pwDialog->show();
}

bool MainWindow::hasOtherDevices() const
{
    return m_selfStore && m_selfStore->inGroup();
}

QString MainWindow::groupOf(const Conversation &c)
{
    const QString g = c.node().groupId();
    return g.isEmpty() ? c.store().expectedGroupId() : g;
}

Conversation *MainWindow::conversationByGroup(const QString &groupId) const
{
    if (groupId.isEmpty())
        return nullptr;
    for (const auto &c : m_convs)
        if (c->store().inGroup() && groupOf(*c) == groupId)
            return c.get();
    return nullptr;
}

QStringList MainWindow::joinedGroups() const
{
    QStringList out;
    for (const auto &c : m_convs)
        if (const QString g = groupOf(*c); c->store().inGroup() && !g.isEmpty() && !out.contains(g))
            out << g;
    return out;
}

QString MainWindow::localName(const QString &groupId) const
{
    const Conversation *c = conversationByGroup(groupId);
    return c ? c->store().name() : QString();
}

std::optional<Invitation> MainWindow::invitationFor(const QString &groupId, const QString &onion,
                                                    const QByteArray &key)
{
    Conversation *c = conversationByGroup(groupId);
    return c ? c->node().invitationForMyDevice(onion, key) : std::nullopt;
}

bool MainWindow::joinConversation(const Invitation &invitation, const QString &name)
{
    return joinLinked(invitation, name);
}

void MainWindow::leaveConversation(const QString &groupId)
{
    Conversation *c = conversationByGroup(groupId);
    if (!c)
        return;
    c->leave();
    c->appendSystem(tr("Vous avez quitté la conversation sur un autre de vos postes."));
    updateStatus();
}

QStringList MainWindow::words() const
{
    return GroupStore::personalWords(m_settings);
}

QStringList MainWindow::readMessages(const QString &groupId) const
{
    const Conversation *c = conversationByGroup(groupId);
    return c ? c->store().readMessages(QDateTime::currentMSecsSinceEpoch()) : QStringList();
}

bool MainWindow::markReadElsewhere(const QString &groupId, const QStringList &ids)
{
    Conversation *c = conversationByGroup(groupId);
    return c && c->markReadElsewhere(ids); // compteurs mis à jour par Conversation::changed
}

QString MainWindow::notifyMode(const QString &groupId, qint64 *timestampMs) const
{
    const Conversation *c = conversationByGroup(groupId);
    if (timestampMs)
        *timestampMs = c ? c->store().notifyModeTime() : 0;
    return c ? c->store().ownNotifyMode() : QString();
}

void MainWindow::setNotifyMode(const QString &groupId, const QString &mode, qint64 timestampMs)
{
    if (Conversation *c = conversationByGroup(groupId))
        c->store().setNotifyMode(mode, timestampMs);
}

QString MainWindow::draft(const QString &groupId, qint64 *timestampMs) const
{
    const Conversation *c = conversationByGroup(groupId);
    if (timestampMs)
        *timestampMs = c ? c->store().draftTime() : 0;
    return c ? c->store().draft() : QString();
}

void MainWindow::setDraft(const QString &groupId, const QString &text, qint64 timestampMs)
{
    Conversation *c = conversationByGroup(groupId);
    if (!c)
        return;
    const QString before = c->store().draft();
    c->store().setDraft(text, timestampMs);
    // Affiché : remplacé seulement si on n'est pas en train de l'écrire ou de modifier un message
    if (c == m_shown && m_editId.isEmpty() && !(m_draftSave && m_draftSave->isActive()) && m_input->text() == before)
        m_input->setText(text);
}

void MainWindow::saveDraft(bool publish)
{
    if (m_draftSave)
        m_draftSave->stop();
    if (!m_shown || !m_editId.isEmpty()) // texte d'un message en cours de modification : pas un brouillon
        return;
    const QString text = m_input->text().left(DeviceSync::MaxDraftLength);
    if (text == m_shown->store().draft())
        return;
    m_shown->store().setDraft(text, QDateTime::currentMSecsSinceEpoch());
    if (publish && m_syncPublish && hasOtherDevices())
        m_syncPublish->start();
}

void MainWindow::addWords(const QStringList &added)
{
    QStringList all = words();
    for (const QString &w : added)
        if (!all.contains(w)) {
            all << w;
            if (m_spell)
                m_spell->addWord(w);
        }
    GroupStore::setPersonalWords(m_settings, all);
    m_input->recheckSpelling();
}

void MainWindow::profileChanged(bool nickname, bool avatar, const QStringList &newWords)
{
    addWords(newWords);
    for (const auto &c : m_convs) {
        if (nickname)
            c->node().announceNickname();
        if (avatar)
            c->node().publishAvatar();
    }
    updateStatus();
}
