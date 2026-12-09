// Synchronisation entre nos postes liés (cf. devicesync.h) : groupe caché de nos postes, et ce que la
// synchronisation demande à la fenêtre (DeviceSync::Hooks)
#include "composer.h"
#include "conversation.h"
#include "devicesync.h"
#include "groupnode.h"
#include "groupstore.h"
#include "mainwindow.h"
#include "spellchecker.h"
#include "switchboard.h"

#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QTimer>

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
