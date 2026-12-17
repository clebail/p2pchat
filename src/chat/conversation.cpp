#include "conversation.h"

#include "appsharing.h"
#include "attachment.h"
#include "avatar.h"
#include "filestore.h"
#include "gamerecord.h"
#include "mentions.h"
#include "notifications.h"
#include "package.h"
#include "packageapp.h"
#include "protocol.h"
#include "scriptrules.h"
#include "theme.h"

#include <QDateTime>
#include <QImage>
#include <QLocale>
#include <QSet>
#include <QSettings>
#include <QThread>
#include <QTimer>

#include <algorithm>
#include <utility>

namespace {

ChatEntry::File::State fileEntryState(int kind)
{
    switch (GroupNode::FileState::Kind(kind)) {
    case GroupNode::FileState::NotDownloaded:
        return ChatEntry::File::NotDownloaded;
    case GroupNode::FileState::Downloading:
        return ChatEntry::File::Downloading;
    case GroupNode::FileState::Waiting:
        return ChatEntry::File::Waiting;
    case GroupNode::FileState::Complete:
        return ChatEntry::File::Complete;
    case GroupNode::FileState::Unknown:
        break;
    }
    return ChatEntry::File::NotDownloaded;
}

} // namespace

Conversation::Conversation(QSettings &settings, const QString &id, const QString &historyPath,
                           const GroupNode::Timing &timing, QObject *parent)
    : QObject(parent), m_id(id), m_store(std::make_unique<GroupStore>(settings, id)),
      m_node(std::make_unique<GroupNode>(*m_store, historyPath, timing)), m_view(new ChatView)
{
    connectNode();
    connectView();
    m_view->setAvatarProvider([this](const QString &onion) { return avatarOf(onion); });
}

Conversation::~Conversation()
{
    for (auto &[game, d] : m_daily)
        stopDaily(d); // il lit les règles, il ne doit plus nous trouver
    m_node.reset(); // avant la vue et le GroupStore, qu'il utilise
    delete m_view;  // si la fenêtre ne l'a pas déjà supprimée
}

void Conversation::loadHistory()
{
    m_view->setModerator(m_node->isAdmin());
    m_loaded.emplace();
    m_node->loadHistory();
    // Non-lus du lancement précédent, encore affichés et pas lus entre-temps sur un autre de nos postes
    QStringList unread;
    qint64 firstTs = 0;
    for (const QString &id : m_store->unreadMessages()) {
        const auto it = m_loaded->constFind(id);
        if (it == m_loaded->constEnd() || m_store->isRead(id) || unread.contains(id))
            continue;
        unread << id;
        firstTs = firstTs ? qMin(firstTs, it.value()) : it.value();
    }
    m_loaded.reset();
    m_store->setUnreadMessages(unread);
    if (!unread.isEmpty()) {
        m_unread = unread;
        m_view->markUnread(QDateTime::fromMSecsSinceEpoch(firstTs));
        emit changed();
    }
    m_view->scrollToBottom();
    rememberName();
}

void Conversation::leave()
{
    rememberName();
    keepName();
    m_node->leaveGroup();
    emit changed();
}

void Conversation::rememberName()
{
    if (m_store->inGroup() && (!m_store->members().isEmpty() || !m_node->sharedName().isEmpty()))
        m_knownName = displayName();
}

void Conversation::keepName()
{
    // Sans membres ni nom partagé, elle s'appellerait « Ancienne conversation » : on garde le dernier nom
    if (!m_knownName.isEmpty())
        m_store->setName(m_knownName);
}

void Conversation::connectNode()
{
    GroupNode *n = m_node.get();
    connect(n, &GroupNode::messageAdded, this, &Conversation::appendMessage);
    connect(n, &GroupNode::messagesReceived, this, &Conversation::onMessagesReceived);
    // Apps que d'autres utilisent et que nous n'avons pas : demandes et offres (cf. appsharing.h)
    m_appSharing = std::make_unique<AppSharing>(*n, *m_store);
    // Jeux : une table chacun (cf. apptable.h)
    for (const QString &game : builtInDailyGames()) {
        auto t = std::make_unique<Apps::Table>(*n, *m_store, game);
        connect(t.get(), &Apps::Table::eventAdded, this,
                [this, game](const Apps::Event &e) { onDailyEvent(game, e); });
        m_tables[game] = std::move(t);
    }
    for (const QString &game : hostedApps()) {
        auto t = std::make_unique<Apps::Table>(*n, *m_store, game);
        m_packageApps[game] = makePackageApp(*t, *Apps::Package::builtIn(game));
        m_tables[game] = std::move(t);
    }
    connect(n, &GroupNode::stateChanged, this, &Conversation::publishPendingDaily); // réseau prêt ?
    connect(n, &GroupNode::historyCleared, this, &Conversation::onHistoryCleared);
    connect(n, &GroupNode::reactionsChanged, this,
            [this](const QString &id) { m_view->setReactions(id, reactionSummary(id)); });
    connect(n, &GroupNode::memberAdded, this, [this](const QString &onion, const QString &nick, bool direct) {
        const QString who = m_store->isMyDevice(onion) ? tr("Votre autre poste") : nick;
        appendSystem(direct ? tr("%1 a rejoint la conversation.").arg(who)
                            : tr("%1 fait partie de la conversation.").arg(who));
    });
    connect(n, &GroupNode::presenceChanged, this,
            [this](const QString &onion, const QString &nick, bool online, const QString &reason) {
                const QString who = m_store->isMyDevice(onion) ? tr("Votre autre poste")
                                    : nick.isEmpty()           ? memberNick(onion)
                                                               : nick;
                m_view->addPresence(who, online, reason);
            });
    connect(n, &GroupNode::identityRejected, this, [this](const QString &, const QString &nick) {
        appendSystem(tr("⚠ Connexion refusée : « %1 » ne présente pas la clé d'identité connue pour ce membre.")
                         .arg(nick));
    });
    connect(n, &GroupNode::keyReplaced, this, [this](const QString &, const QString &nick) {
        appendSystem(tr("⚠ La clé d'identité annoncée pour « %1 » par un autre membre était fausse : remplacée par "
                        "la vraie, vue sur une connexion directe. Les messages reçus avant à ce nom ont pu être falsifiés.")
                         .arg(nick));
    });
    connect(n, &GroupNode::invalidMessage, this, [this](const QString &author) {
        appendSystem(tr("⚠ Message attribué à « %1 » rejeté : signature invalide.").arg(author));
    });
    connect(n, &GroupNode::sendingLimited, this, [this](const QString &, const QString &nick) {
        appendSystem(nick.isEmpty()
                         ? tr("⚠ Les membres que ce poste n'a jamais pu joindre ont atteint leur limite d'envoi commune "
                              "sur 30 jours : leurs nouveaux messages sont refusés.")
                         : tr("⚠ %1 a atteint la limite d'envoi sur 30 jours : ses nouveaux messages sont refusés.").arg(nick));
    });
    connect(n, &GroupNode::memberExcluded, this, [this](const QString &, const QString &nick, const QString &by) {
        appendSystem(tr("%1 ne fait plus partie du groupe (exclusion par %2).").arg(nick, by));
    });
    connect(n, &GroupNode::secretRenewed, this, [this](const QString &by) {
        appendSystem(tr("Nouveau secret du groupe (renouvelé par %1) : les anciens codes d'invitation ne "
                        "fonctionnent plus.").arg(by));
    });
    connect(n, &GroupNode::memberLeft, this, [this](const QString &, const QString &nick) {
        appendSystem(tr("%1 a quitté le groupe.").arg(nick));
    });
    connect(n, &GroupNode::excludedFromGroup, this, [this](const QString &by) {
        keepName(); // groupe déjà quitté : le nom retenu avant l'exclusion
        appendSystem(tr("⚠ %1 vous a exclu du groupe. L'historique est conservé ; il faudra une nouvelle "
                        "invitation pour revenir.").arg(by));
        emit excludedFromGroup(by);
        emit changed();
    });
    connect(n, &GroupNode::adminChanged, this,
            [this](const QString &, const QString &nick, bool admin, const QString &by) {
                appendSystem(admin ? tr("%1 est maintenant administrateur (nommé par %2).").arg(nick, by)
                         : nick == by ? tr("%1 n'est plus administrateur.").arg(nick)
                                      : tr("%1 n'est plus administrateur (décision de %2).").arg(nick, by));
            });
    connect(n, &GroupNode::sharedNameChanged, this, [this](const QString &name, const QString &by) {
        appendSystem(name.isEmpty() ? tr("%1 a retiré le nom de la conversation.").arg(by)
                                    : tr("%1 a nommé la conversation « %2 ».").arg(by, name));
    });
    connect(n, &GroupNode::conversationAvatarChanged, this, [this](bool removed, const QString &by) {
        m_conversationAvatar.reset();
        appendSystem(removed ? tr("%1 a retiré l'avatar de la conversation.").arg(by)
                             : tr("%1 a changé l'avatar de la conversation.").arg(by));
        emit changed();
    });
    connect(n, &GroupNode::directInvitation, this,
            [this](const QString &, const QString &nick, const Invitation &inv, const QString &name) {
                emit directInvitation(nick, inv, name);
            });
    connect(n, &GroupNode::stateChanged, this, [this] {
        m_conversationAvatar.reset(); // groupe quitté : effacé avec lui
        m_view->setModerator(m_node->isAdmin());
        rememberName();
        emit changed();
    });
    connect(n, &GroupNode::avatarChanged, this, [this](const QString &onion) {
        forgetAvatar(onion);
        emit avatarChanged(onion);
    });
    connect(n, &GroupNode::typingChanged, this, &Conversation::changed);
    connect(n, &GroupNode::fileChanged, this, &Conversation::updateFileEntry);
    connect(n, &GroupNode::messageEdited, this, &Conversation::onMessageEdited);
}

void Conversation::connectView()
{
    connect(m_view, &ChatView::fileRequested, this, [this](const QString &id, ChatView::FileAction action, const QString &name) {
        switch (action) {
        case ChatView::FileAction::Download:
            m_node->download(id);
            break;
        case ChatView::FileAction::Cancel:
            m_node->cancelDownload(id);
            break;
        case ChatView::FileAction::Open:
            emit openFileRequested(id, name);
            break;
        case ChatView::FileAction::SaveAs:
            emit saveFileRequested(id, name);
            break;
        }
    });
    connect(m_view, &ChatView::replyRequested, this, &Conversation::replyRequested);
    connect(m_view, &ChatView::editRequested, this, &Conversation::editRequested);
    connect(m_view, &ChatView::deleteRequested, this, &Conversation::deleteRequested);
    connect(m_view, &ChatView::linkClicked, this, &Conversation::linkClicked);
    connect(m_view, &ChatView::reactionToggled, this,
            [this](const QString &id, const QString &emoji) { m_node->react(id, emoji); });
}

// ---------------------------------------------------------------- Ce que la fenêtre en montre

bool Conversation::isBlank() const
{
    return !m_store->inGroup() && m_view->chatModel()->rowCount() == 0;
}

QString Conversation::displayName() const
{
    // Nom gardé au départ (seulement hors du groupe : en groupe, seul celui de l'administrateur compte)
    if (!m_store->inGroup() && !m_store->name().isEmpty())
        return m_store->name();
    if (const QString shared = m_node->sharedName(); !shared.isEmpty())
        return shared; // choisi par un administrateur
    QStringList names;
    for (const Member &m : otherMembers())
        names << (m.nick.isEmpty() ? tr("?") : m.nick);
    names.removeDuplicates(); // une personne, plusieurs postes
    if (!names.isEmpty())
        return names.join(", ");
    return m_store->inGroup() ? tr("Nouvelle conversation") : isBlank() ? tr("Conversation vierge")
                                                                         : tr("Ancienne conversation");
}

QImage Conversation::avatarOf(const QString &onion) const
{
    auto it = m_avatars.constFind(onion);
    if (it == m_avatars.constEnd())
        it = m_avatars.insert(onion, Avatar::decode(Avatar::image(m_store->avatarRecord(onion))));
    return *it;
}

QImage Conversation::conversationAvatar() const
{
    if (!m_conversationAvatar)
        m_conversationAvatar = Avatar::decode(m_node->conversationAvatar());
    return *m_conversationAvatar;
}

QPixmap Conversation::avatarPixmap(int side, qreal ratio) const
{
    const QString shared = m_node->sharedName();
    const QString name = shared.isEmpty() ? displayName() : shared;
    const QString group = m_node->groupId();
    return ChatView::roundAvatar(conversationAvatar(), name, side, ratio, group.isEmpty() ? name : group);
}

void Conversation::forgetAvatar(const QString &onion)
{
    if (m_avatars.remove(onion) > 0 && m_view)
        m_view->viewport()->update();
}

QList<Member> Conversation::otherMembers() const
{
    QList<Member> list;
    for (const Member &m : m_store->members())
        if (!m_store->isMyDevice(m.onion))
            list << m;
    return list;
}

QString Conversation::subtitle() const
{
    const QList<Member> list = otherMembers(); // nos autres postes ne comptent pas
    const QString dot = QStringLiteral("<span style='color:%1'>●</span> ");
    if (!m_store->inGroup())
        return isBlank() ? tr("Nouvelle conversation") : tr("Vous avez quitté cette conversation");
    if (list.isEmpty())
        return dot.arg(Theme::hex(Theme::colors().pending)) + tr("En attente de la première personne invitée…");
    if (const QString typing = typingText(); !typing.isEmpty())
        return dot.arg(Theme::hex(Theme::colors().success)) + QStringLiteral("<i>%1</i>").arg(typing.toHtmlEscaped());
    // Les membres vus en ligne par un autre sont joignables : nos messages passent par lui
    // Par personne : en ligne dès qu'un de ses postes l'est (directement de préférence)
    const QHash<QString, QString> relayed = m_node->relayedOnline();
    QStringList persons, online;
    QHash<QString, QString> shown; // personne -> nom affiché si en ligne
    for (const Member &m : list) {
        const QByteArray personKey = m_store->personOf(m.onion);
        const QString person = personKey.isEmpty() ? m.onion : QString::fromLatin1(personKey.toHex());
        if (!persons.contains(person))
            persons << person;
        if (m_node->isConnected(m.onion))
            shown.insert(person, m.nick.toHtmlEscaped());
        else if (relayed.contains(m.onion) && !shown.contains(person))
            shown.insert(person, tr("%1 (via %2)").arg(m.nick, memberNick(relayed.value(m.onion))).toHtmlEscaped());
    }
    bool allDirect = true;
    for (const QString &person : std::as_const(persons))
        if (shown.contains(person)) {
            online << shown.value(person);
            allDirect = allDirect && !shown.value(person).contains(QStringLiteral(" (via "));
        }
    if (online.isEmpty())
        return dot.arg(Theme::hex(Theme::colors().disabled)) + tr("Personne n'est en ligne");
    if (online.size() == persons.size() && allDirect)
        return dot.arg(Theme::hex(Theme::colors().success)) + (persons.size() == 1 ? tr("En ligne") : tr("Tout le monde est en ligne"));
    return dot.arg(Theme::hex(Theme::colors().success)) + tr("En ligne : %1").arg(online.join(", "));
}

QString Conversation::subtitleToolTip() const
{
    const QHash<QString, QString> relayed = m_node->relayedOnline();
    QStringList tips;
    for (const Member &m : m_store->members()) {
        const bool connected = m_node->isConnected(m.onion), attempting = m_node->isAttempting(m.onion);
        QString state = connected                   ? tr("en ligne")
                        : relayed.contains(m.onion) ? tr("en ligne via %1").arg(memberNick(relayed.value(m.onion)))
                        : attempting                ? tr("connexion…")
                                                    : tr("hors ligne");
        if (relayed.contains(m.onion) && attempting)
            state += tr(", connexion directe…");
        if (const QStringList missing = Protocol::missingFeatures(m_node->peerVersion(m.onion));
            connected && !missing.isEmpty())
            state += tr(" — ancienne version de P2P Chat (ne voit pas %1)").arg(missing.join(", "));
        if (!connected && !m_node->lastError(m.onion).isEmpty())
            state += " — " + m_node->lastError(m.onion);
        if (!connected && !attempting && m_node->nextTry(m.onion) > QDateTime::currentMSecsSinceEpoch())
            state += tr(" (nouvel essai à %1)")
                         .arg(QDateTime::fromMSecsSinceEpoch(m_node->nextTry(m.onion)).toString("HH:mm:ss"));
        const QString nick = m_store->isMyDevice(m.onion) ? tr("Vous (autre poste)") : m.nick;
        const QString name = m_store->isVerified(m.onion) ? tr("%1 ✔").arg(nick) : nick;
        tips << QStringLiteral("%1 : %2").arg(name, state).toHtmlEscaped();
    }
    return tips.isEmpty() ? QString() : "<p>" + tips.join("<br>") + "</p>";
}

// ---------------------------------------------------------------- Non-lus et notifications

void Conversation::addUnread(const QStringList &ids, qint64 firstTs)
{
    m_view->markUnread(QDateTime::fromMSecsSinceEpoch(firstTs));
    m_unread += ids;
    m_store->setUnreadMessages(m_unread);
    emit changed();
}

void Conversation::markRead()
{
    m_view->revealUnreadMarker();
    if (m_unread.isEmpty())
        return;
    const QStringList ids = m_unread;
    m_unread.clear();
    m_store->setUnreadMessages({});
    emit changed();
    markSeen(ids);
}

void Conversation::markSeen(const QStringList &ids)
{
    if (!m_store->addReadMessages(ids, QDateTime::currentMSecsSinceEpoch()).isEmpty())
        emit read();
}

bool Conversation::markReadElsewhere(const QStringList &ids)
{
    if (m_store->addReadMessages(ids, QDateTime::currentMSecsSinceEpoch()).isEmpty())
        return false;
    const int before = int(m_unread.size());
    for (const QString &id : ids)
        m_unread.removeAll(id);
    if (int(m_unread.size()) != before) {
        m_store->setUnreadMessages(m_unread);
        if (m_unread.isEmpty())
            m_view->clearUnreadMarker(); // tout lu là-bas
        emit changed();
    }
    return true;
}

bool Conversation::notificationsAllowed(bool forMe, qint64 pausedUntil, qint64 nowMs) const
{
    return Notifications::shouldNotify(Notifications::modeFromString(m_store->notifyMode()), pausedUntil, nowMs,
                                       forMe);
}

void Conversation::appendSystem(const QString &text)
{
    m_view->addSystem(text);
}

// ---------------------------------------------------------------- Jeux du jour

namespace {

// État local d'un jeu (cf. Apps::Table::localState) : « Started » = « <jour>;<début> » pour le chrono,
// « Pending » = « <jour>;<fini à>;<contenu> » pour un résultat qui attend le réseau,
// « Progress » = « <jour>;<coups> » pour une partie en cours
const QString StartedKey = QStringLiteral("Started"), ProgressKey = QStringLiteral("Progress"),
              PendingKey = QStringLiteral("Pending");

// Les règles d'un jeu du jour : celles de son paquet, installé ou intégré (cf. src/apps/packages)
std::unique_ptr<Apps::ScriptRules> makeRules(const QString &game, const QString &groupId,
                                        const std::optional<Apps::Package> &installed)
{
    QString error;
    std::optional<Apps::Package> package = installed ? installed : Apps::Package::builtIn(game, &error);
    if (package)
        return std::make_unique<Apps::ScriptRules>(std::move(*package), groupId);
    qWarning().noquote() << "[jeux] paquet introuvable :" << game << error;
    return nullptr;
}

} // namespace

QString Conversation::personName(const QByteArray &personKey) const
{
    if (personKey.isEmpty())
        return {};
    if (personKey == m_store->personKey())
        return tr("vous");
    for (const Member &m : m_store->members())
        if (m_store->personOf(m.onion) == personKey && !m_store->isMyDevice(m.onion))
            return memberNick(m.onion);
    return {};
}

void Conversation::setInstalledApps(const QList<Apps::Package> &packages)
{
    m_appSharing->setInstalled(packages);
    m_installed.clear();
    QSet<QString> hosted, daily; // ce qui reste installé, par sorte
    for (const Apps::Package &p : packages) {
        // Les identifiants des jeux intégrés restent les leurs (Apps::Library les refuse déjà)
        if (!Apps::Package::isKnownKind(p.kind) || p.fingerprint.isEmpty() || Apps::Package::reservedIds().contains(p.id))
            continue;
        m_installed << p;
        if (!m_tables.count(p.id)) {
            auto t = std::make_unique<Apps::Table>(*m_node, *m_store, p.id);
            connect(t.get(), &Apps::Table::eventAdded, this, [this, id = p.id](const Apps::Event &e) {
                if (m_installedDaily.contains(id))
                    onDailyEvent(id, e);
            });
            m_tables[p.id] = std::move(t);
        }
        if (p.kind == QLatin1String("daily")) {
            daily.insert(p.id);
            if (m_installedDaily.value(p.id).fingerprint == p.fingerprint)
                continue;
            dropDaily(p.id); // l'ancienne version : son tableau, ses annonces
            m_installedDaily.insert(p.id, p);
            emit dailyChanged(p.id);
            continue;
        }
        hosted.insert(p.id);
        const auto it = m_packageApps.find(p.id);
        if (it != m_packageApps.end() && it->second->package().fingerprint == p.fingerprint)
            continue;
        if (it != m_packageApps.end())
            m_packageApps.erase(it); // l'ancienne version, avant sa table
        m_packageApps[p.id] = makePackageApp(*m_tables.at(p.id), p);
    }
    // Désinstallés (ou d'une autre sorte désormais) : leur hôte, puis leur table si plus rien ne s'en sert
    QSet<QString> gone;
    for (auto it = m_packageApps.begin(); it != m_packageApps.end();) {
        if (it->second->package().fingerprint.isEmpty() || hosted.contains(it->first)) {
            ++it;
            continue;
        }
        gone.insert(it->first);
        it = m_packageApps.erase(it);
    }
    for (const QString &id : m_installedDaily.keys())
        if (!daily.contains(id)) {
            dropDaily(id);
            m_installedDaily.remove(id);
            gone.insert(id);
            emit dailyChanged(id);
        }
    for (const QString &id : gone)
        if (!hosted.contains(id) && !daily.contains(id))
            m_tables.erase(id);
}

qint64 Conversation::now() const
{
    return m_clock ? m_clock() : QDateTime::currentMSecsSinceEpoch();
}

std::unique_ptr<PackageApp> Conversation::makePackageApp(Apps::Table &table, const Apps::Package &package)
{
    PackageApp::Hooks hooks{[this] { return otherPlayers(); },
                             [this](const QString &onion) { return memberNick(onion); },
                             [this](const QString &text, const QDateTime &ts) { m_view->addSystem(text, ts); },
                             [this] { return now(); }};
    return std::make_unique<PackageApp>(table, package, std::move(hooks));
}

void Conversation::dropDaily(const QString &game)
{
    const auto it = m_daily.find(game);
    if (it == m_daily.end())
        return;
    stopDaily(it->second); // il lit les règles qu'on va détruire
    m_daily.erase(it);
}

void Conversation::stopDaily(DailyGame &d)
{
    if (!d.worker)
        return;
    d.worker->disconnect(this);
    d.stop->request(); // le calcul du jour en cours s'interrompt, les suivants ne commencent pas
    d.worker->wait();
    d.worker = nullptr; // il se supprime tout seul (deleteLater)
    d.stop.reset();
}

void Conversation::onHistoryCleared()
{
    // Les enregistrements effacés ne reviendront pas (cf. GroupStore::clearedBefore) : plus de résultats, plus
    // d'annonces ; les données des jours restent (elles ne dépendent que de la date et de la conversation)
    for (auto &[game, d] : m_daily) {
        if (d.board)
            d.board->clear();
        d.announce.clear();
        d.announced.clear();
    }
    for (const QString &game : dailyGames())
        emit dailyChanged(game);
}

QString Conversation::dailyTag(const QString &game) const
{
    const auto it = m_installedDaily.constFind(game);
    return it == m_installedDaily.constEnd() ? QString() : it->recordPrefix();
}

bool Conversation::ownDaily(const QString &game, Apps::Event *event) const
{
    return Apps::Package::stripPrefix(dailyTag(game), &event->payload); // une autre version : jamais mêlée
}

QList<Conversation::AppEntry> Conversation::apps()
{
    auto text = [](const Apps::Package &p) {
        QString description = p.description;
        if (!description.isEmpty())
            description[0] = description[0].toLower();
        return description.isEmpty() ? p.name : tr("%1, %2").arg(p.name, description);
    };
    const QDate today = Daily::todayUtc(now());
    QList<AppEntry> out;
    auto add = [&](const Apps::Package &p, AppEntry::Section section) {
        AppEntry e;
        e.id = p.id;
        e.icon = p.icon.isEmpty() ? QStringLiteral("🎮") : p.icon;
        e.section = section;
        e.daily = p.kind == QLatin1String("daily");
        QString payload;
        e.played = e.daily && dailyReady(p.id) && dailyResult(p.id, today, &payload);
        const PackageApp *host = e.daily ? nullptr : packageApp(p.id);
        const QString written = host ? host->menuText() : QString();
        e.text = !written.isEmpty() ? written : (e.played ? QStringLiteral("✔ ") : QString()) + text(p);
        out << e;
    };
    for (const QString &id : builtInDailyGames())
        if (const std::optional<Apps::Package> p = Apps::Package::builtIn(id))
            add(*p, AppEntry::BuiltInDaily);
    for (const QString &id : hostedApps())
        if (const std::optional<Apps::Package> p = Apps::Package::builtIn(id))
            add(*p, AppEntry::BuiltIn);
    for (const Apps::Package &p : std::as_const(m_installed))
        add(p, AppEntry::Installed);
    return out;
}

QStringList Conversation::hostedApps()
{
    static const QStringList games = [] {
        QStringList free, others;
        for (const QString &id : Apps::Package::builtInIds()) {
            const std::optional<Apps::Package> p = Apps::Package::builtIn(id);
            if (p && PackageApp::hosts(*p))
                (p->kind == QLatin1String("free") ? free : others) << id;
        }
        return free + others;
    }();
    return games;
}

QList<QPair<QString, QString>> Conversation::otherPlayers() const
{
    QList<QPair<QString, QString>> out;
    QSet<QString> seen{dailyPlayer()};
    for (const Member &m : m_store->members()) {
        const QString player = m_node->playerOf(m.onion);
        if (player.isEmpty() || m_store->isMyDevice(m.onion) || seen.contains(player))
            continue;
        seen.insert(player);
        out.append({player, memberNick(m.onion)});
    }
    std::sort(out.begin(), out.end(), [](const auto &a, const auto &b) {
        return QString::localeAwareCompare(a.second, b.second) < 0;
    });
    return out;
}

PackageApp *Conversation::packageApp(const QString &game) const
{
    const auto it = m_packageApps.find(game);
    return it == m_packageApps.end() ? nullptr : it->second.get();
}

QStringList Conversation::dailyGames() const
{
    QStringList games = builtInDailyGames();
    QStringList installed = m_installedDaily.keys();
    installed.sort();
    return games + installed;
}

QStringList Conversation::builtInDailyGames()
{
    static const QStringList games = [] {
        QStringList out;
        for (const QString &id : Apps::Package::builtInIds()) {
            const std::optional<Apps::Package> p = Apps::Package::builtIn(id);
            if (p && p->kind == QLatin1String("daily"))
                out << id;
        }
        return out;
    }();
    return games;
}

const Apps::Package *Conversation::dailyPackage(const QString &game)
{
    Daily::Board *board = daily(game);
    return board ? &board->rules().package() : nullptr;
}

Daily::Board *Conversation::daily(const QString &game)
{
    const QString group = m_node->groupId();
    if (group.isEmpty() || !dailyGames().contains(game))
        return nullptr;
    DailyGame &d = m_daily[game];
    if (!d.board || d.groupId != group) {
        stopDaily(d); // il lit les règles qu'on va remplacer
        const auto installed = m_installedDaily.constFind(game);
        std::unique_ptr<Apps::ScriptRules> rules = makeRules(
            game, group,
            installed == m_installedDaily.constEnd() ? std::nullopt : std::optional<Apps::Package>(*installed));
        if (!rules) { // paquet introuvable : pas de tableau sans règles
            m_daily.erase(game);
            return nullptr;
        }
        d.board = std::make_unique<Daily::Board>(std::move(rules));
        d.groupId = group;
        if (const Apps::Table *t = table(game))
            for (Apps::Event e : t->events())
                if (ownDaily(game, &e))
                    d.board->add(e);
    }
    return d.board.get();
}

Daily::PlayerOf Conversation::dailyPlayerOf() const
{
    const GroupNode *node = m_node.get();
    return [node](const QString &onion) { return node->playerOf(onion); };
}

QString Conversation::dailyPlayer() const
{
    return m_node->ownPlayer();
}

void Conversation::onDailyEvent(const QString &game, Apps::Event event)
{
    if (!ownDaily(game, &event))
        return;
    const auto it = m_daily.find(game);
    if (it != m_daily.end() && it->second.board && it->second.groupId == m_node->groupId())
        it->second.board->add(event);
    // Chargé, rattrapé ou reçu à l'instant : annoncé à sa date dans la conversation (s'il est valable), tant que son
    // jour est de ceux qu'on garde (la série)
    const QDate day = QDate::fromString(event.round, Qt::ISODate);
    const QDate today = Daily::todayUtc(now());
    DailyGame &d = m_daily[game];
    if (day.isValid() && day <= today && day >= today.addDays(-Daily::StreakDays))
        d.announce << event;
    // Un chargement ou un rattrapage en apporte des centaines : annonces et fenêtres une fois pour tous (chaque
    // passage classe tous les résultats du jour)
    if (std::exchange(d.queued, true))
        return;
    QTimer::singleShot(0, this, [this, game] {
        const auto it = m_daily.find(game);
        if (it == m_daily.end() || !std::exchange(it->second.queued, false))
            return; // jeu retiré entre-temps
        if (!it->second.announce.isEmpty())
            prepareDaily(game);
        emit dailyChanged(game);
    });
}

bool Conversation::dailyReady(const QString &game)
{
    Daily::Board *board = daily(game);
    if (!board)
        return false;
    for (const QDate &day : board->neededDays(Daily::todayUtc(now())))
        if (!board->rules().ready(day))
            return false;
    return true;
}

void Conversation::prepareDaily(const QString &game)
{
    Daily::Board *board = daily(game);
    DailyGame &d = m_daily[game];
    if (!board || d.worker)
        return; // calcul en cours : il reprendra ce qui manque à la fin
    QList<QDate> missing;
    for (const QDate &day : board->neededDays(Daily::todayUtc(now())))
        if (!board->rules().ready(day))
            missing << day;
    if (missing.isEmpty()) {
        announceDaily(game);
        return;
    }
    // Les règles ne sont lues que pour calculer (compute est pur) ; elles vivent tant que nous (cf. ~Conversation)
    const Apps::ScriptRules *rules = &board->rules();
    const QString group = d.groupId;
    struct Day
    {
        QDate day;
        QJsonValue data;
        QString error;
    };
    auto done = std::make_shared<QList<Day>>();
    d.stop = std::make_shared<Apps::Stop>();
    d.worker = QThread::create([missing, rules, done, stop = d.stop] {
        for (const QDate &day : missing) {
            QString error;
            QJsonValue data = rules->compute(day, stop.get(), &error);
            done->append({day, std::move(data), error});
        }
    });
    connect(d.worker, &QThread::finished, d.worker, &QObject::deleteLater);
    connect(d.worker, &QThread::finished, this, [this, game, done, group] {
        DailyGame &g = m_daily[game];
        g.worker = nullptr;
        g.stop.reset();
        if (g.board && g.groupId == group)
            for (const Day &d : *done)
                g.board->rules().install(d.day, d.data, d.error);
        prepareDaily(game); // ce qui a pu s'ajouter entre-temps, puis les annonces
        emit dailyChanged(game);
    });
    // Pile de 8 Mo partout (par défaut : 512 Ko sous macOS, 1 Mo sous Windows) : le moteur JavaScript s'en sert pour
    // ses récursions natives, que seul l'espace restant arrête proprement (cf. APP_PLATFORM.md, « The sandbox »)
    d.worker->setStackSize(8u << 20);
    d.worker->start(QThread::LowPriority);
}

QString Conversation::dailyAnnouncement(const QString &game, const Daily::Result &r) const
{
    // Écrite par le paquet (announce) : sans elle, rien dans le fil
    auto it = m_daily.find(game);
    if (it == m_daily.end() || !it->second.board)
        return {};
    Apps::ScriptRules *rules = &it->second.board->rules();
    const QJsonObject score{{"solved", r.score.solved},          {"rank", r.score.rank},
                            {"ms", double(r.score.ms)},          {"time", formatDuration(r.score.ms)},
                            {"me", r.player == dailyPlayer()},   {"name", memberNick(r.author)}};
    const std::optional<QJsonValue> text = rules->call(QStringLiteral("announce"), {score});
    const QString line = text ? text->toString() : QString();
    return line.isEmpty() ? QString() : rules->package().announcement(line);
}

void Conversation::announceDaily(const QString &game)
{
    Daily::Board *board = daily(game);
    DailyGame &d = m_daily[game];
    if (!board || d.announce.isEmpty())
        return;
    const QList<Apps::Event> pending = std::exchange(d.announce, {});
    QHash<QDate, QHash<QString, Daily::Result>> ranked; // résultats retenus de chaque jour, par identifiant (une fois)
    for (const Apps::Event &event : pending) {
        const QDate day = QDate::fromString(event.round, Qt::ISODate);
        const QString &id = event.id;
        if (d.announced.contains(id))
            continue;
        if (!board->rules().ready(day)) {
            d.announce << event; // données pas encore calculées : au prochain passage
            continue;
        }
        auto results = ranked.constFind(day);
        if (results == ranked.cend()) {
            QHash<QString, Daily::Result> byId;
            for (const Daily::Result &r : board->results(day, dailyPlayerOf()))
                byId.insert(r.id, r);
            results = ranked.insert(day, byId);
        }
        const auto r = results->constFind(id);
        if (r == results->cend())
            continue; // pas valable, ou moins bon qu'un autre résultat de la même personne
        d.announced.insert(id);
        const QString text = dailyAnnouncement(game, *r);
        if (!text.isEmpty())
            m_view->addSystem(text, QDateTime::fromMSecsSinceEpoch(r->ts));
    }
}

Apps::Table *Conversation::table(const QString &game) const
{
    const auto it = m_tables.find(game);
    return it == m_tables.end() ? nullptr : it->second.get();
}

qint64 Conversation::dailyStartedAt(const QString &game, const QDate &dayUtc) const
{
    const Apps::Table *t = table(game);
    const QList<QByteArray> parts = t ? t->localState(StartedKey).split(';') : QList<QByteArray>();
    return parts.size() == 2 && parts[0] == Daily::roundOf(dayUtc).toLatin1() ? parts[1].toLongLong() : 0;
}

void Conversation::startDaily(const QString &game, const QDate &dayUtc, qint64 nowMs)
{
    Apps::Table *t = table(game);
    if (t && dailyStartedAt(game, dayUtc) == 0) // une partie par jour : celle de la veille est remplacée
        t->setLocalState(StartedKey, Daily::roundOf(dayUtc).toLatin1() + ';' + QByteArray::number(nowMs));
}

QString Conversation::dailyProgress(const QString &game, const QDate &dayUtc) const
{
    const Apps::Table *t = table(game);
    const QByteArray state = t ? t->localState(ProgressKey) : QByteArray();
    const QByteArray prefix = Daily::roundOf(dayUtc).toLatin1() + ';';
    return state.startsWith(prefix) ? QString::fromUtf8(state.mid(prefix.size())) : QString();
}

void Conversation::setDailyProgress(const QString &game, const QDate &dayUtc, const QString &moves)
{
    if (Apps::Table *t = table(game))
        t->setLocalState(ProgressKey,
                         moves.isEmpty() ? QByteArray() : Daily::roundOf(dayUtc).toLatin1() + ';' + moves.toUtf8());
}

bool Conversation::dailyPending(const QString &game) const
{
    const Apps::Table *t = table(game);
    return t && !t->localState(PendingKey).isEmpty();
}

void Conversation::publishPendingDaily()
{
    if (m_node->ownOnion().isEmpty())
        return;
    for (const QString &game : dailyGames()) {
        Apps::Table *t = table(game);
        const QByteArray state = t ? t->localState(PendingKey) : QByteArray();
        if (state.isEmpty())
            continue;
        const int a = int(state.indexOf(';')), b = int(state.indexOf(';', a + 1));
        if (a > 0 && b > a) {
            const QString round = QString::fromLatin1(state.left(a));
            const qint64 finishedAt = state.mid(a + 1, b - a - 1).toLongLong();
            const QString payload = QString::fromUtf8(state.mid(b + 1));
            if (!t->publish(round, QString::fromLatin1(Daily::ResultKind), payload, finishedAt))
                continue; // réessayé au prochain changement d'état
        }
        t->setLocalState(PendingKey, {}); // publié (ou illisible : abandonné)
        emit dailyChanged(game);
    }
}

bool Conversation::dailyResult(const QString &game, const QDate &dayUtc, QString *payload)
{
    const Apps::Table *t = table(game);
    if (!t)
        return false;
    // En attente du réseau
    const QByteArray pending = t->localState(PendingKey);
    if (pending.startsWith(Daily::roundOf(dayUtc).toLatin1() + ';')) {
        const int b = int(pending.indexOf(';', pending.indexOf(';') + 1));
        Apps::Event e;
        e.payload = QString::fromUtf8(pending.mid(b + 1));
        if (b > 0 && ownDaily(game, &e)) {
            *payload = e.payload;
            return true;
        }
    }
    Daily::Board *board = daily(game);
    if (!board)
        return false;
    const QString me = dailyPlayer();
    for (const Daily::Result &r : board->results(dayUtc, dailyPlayerOf())) {
        if (r.player != me)
            continue;
        for (Apps::Event e : t->events())
            if (e.id == r.id && ownDaily(game, &e)) {
                *payload = e.payload;
                return true;
            }
    }
    return false;
}

bool Conversation::submitDaily(const QString &game, const QString &result)
{
    Apps::Table *t = table(game);
    if (!t)
        return false; // désinstallé pendant la partie
    const QString payload = dailyTag(game) + result; // un jeu installé cite sa version
    const qint64 now = this->now();
    const QString round = Daily::roundOf(Daily::todayUtc(now));
    if (t->publish(round, QString::fromLatin1(Daily::ResultKind), payload, now))
        return true;
    t->setLocalState(PendingKey, round.toLatin1() + ';' + QByteArray::number(now) + ';' + payload.toUtf8());
    emit dailyChanged(game);
    return false;
}

QString Conversation::formatDuration(qint64 ms)
{
    const qint64 s = ms / 1000;
    if (s >= 3600)
        return QStringLiteral("%1:%2:%3")
            .arg(s / 3600)
            .arg((s / 60) % 60, 2, 10, QLatin1Char('0'))
            .arg(s % 60, 2, 10, QLatin1Char('0'));
    return QStringLiteral("%1:%2").arg(s / 60).arg(s % 60, 2, 10, QLatin1Char('0'));
}

// ---------------------------------------------------------------- Messages

void Conversation::appendMessage(const QJsonObject &msg, bool mine, GroupNode::Trust nodeTrust)
{
    const ChatEntry::Trust trust = nodeTrust == GroupNode::Trust::Verified   ? ChatEntry::Verified
                                   : nodeTrust == GroupNode::Trust::Unsigned ? ChatEntry::Unsigned
                                                                             : ChatEntry::Invalid;
    const qint64 ms = Protocol::jsonInteger(msg.value("ts"));
    const QDateTime ts = ms > 0 ? QDateTime::fromMSecsSinceEpoch(ms) : QDateTime::currentDateTime();
    if (m_loaded && !Protocol::Message::id(msg).isEmpty())
        m_loaded->insert(Protocol::Message::id(msg), ts.toMSecsSinceEpoch());
    // Image : seulement si elle est bien signée par l'auteur et décodable sans risque
    QByteArray imageData;
    QImage image;
    if (trust == ChatEntry::Verified && msg.contains("img")) {
        imageData = m_node->verifiedImage(msg, mine);
        image = Attachment::decode(imageData);
    }
    // Fichier joint : seulement si sa fiche est bien signée par l'auteur
    std::optional<Files::FileInfo> file;
    if (trust == ChatEntry::Verified && msg.contains("f"))
        file = m_node->verifiedFile(msg, mine);
    const QString text = Protocol::Message::caption(msg, !image.isNull() || file.has_value());
    QList<QPair<int, int>> spans;
    const QList<Mentions::Span> found = Mentions::find(text, mentionNames());
    for (const Mentions::Span &m : found)
        spans.append({m.start, m.length});
    const QString id = Protocol::Message::id(msg);
    ChatEntry e;
    e.author = Protocol::cleanNick(msg.value("n").toString());
    // Écrit sur un autre de nos postes (postes liés, signature vérifiée) : de nous aussi, mais modifiable de là-bas
    const bool fromMe = mine || (trust == ChatEntry::Verified && m_store->isMyDevice(msg.value("a").toString()));
    if (!fromMe && trust == ChatEntry::Verified) { // le ✔ ne vaut que pour un message bien signé
        e.authorOnion = msg.value("a").toString();
        e.authorVerified = m_store->isVerified(e.authorOnion);
    }
    e.text = text;
    e.ts = ts;
    e.mine = fromMe;
    e.sentHere = mine;
    e.trust = trust;
    e.mentions = spans;
    e.mentionsMe = !fromMe && (Mentions::mentions(found, m_store->nickname()) || repliesToMe(msg));
    if (trust == ChatEntry::Verified) { // identifiants et citations : seulement pour les messages authentiques
        e.id = id;
        e.replyTo = m_node->verifiedReplyTo(msg, mine);
        if (file) {
            e.file.id = file->id();
            e.file.name = file->name;
            e.file.mime = file->mime;
            e.file.size = file->size;
            e.file.risky = Files::isRisky(file->name);
            e.file.state = fileEntryState(m_node->fileState(e.file.id).kind);
            e.file.received = m_node->fileState(e.file.id).received;
            e.file.total = file->chunkCount();
        }
        if (!image.isNull()) {
            e.image = Attachment::thumbnail(image);
            e.imageData = imageData;
            e.animated = Attachment::isAnimated(imageData);
        }
    }
    e.reactions = reactionSummary(e.id); // réactions arrivées avant le message (synchronisation)
    m_view->addMessage(e);
    m_preview = mine ? tr("Vous : %1").arg(notificationBody(msg)) : tr("%1 : %2").arg(e.author, notificationBody(msg));
    m_previewId = e.id;
    if (!e.id.isEmpty() && m_node->latestEdit(msg))
        onMessageEdited(e.id); // modifié avant même d'arriver ici (synchronisation, historique)
    emit changed();
}

void Conversation::onMessagesReceived(const QList<QJsonObject> &received, bool catchUp)
{
    // Écrits sur un autre de nos postes, ou déjà lus sur l'un d'eux : rien à signaler
    QList<QJsonObject> messages;
    QStringList ids;
    for (const QJsonObject &m : received)
        if (!m_store->isMyDevice(m.value("a").toString()) && !m_store->isRead(Protocol::Message::id(m))) {
            messages << m;
            ids << Protocol::Message::id(m);
        }
    if (messages.isEmpty())
        return;
    int mentioned = 0;
    qint64 firstTs = 0;
    for (const QJsonObject &m : messages) {
        mentioned += (mentionsMe(m) || repliesToMe(m)) ? 1 : 0;
        const qint64 ts = Protocol::Message::timestamp(m);
        firstTs = firstTs ? qMin(firstTs, ts) : ts;
    }
    const int count = int(messages.size());
    if (count == 1 || !catchUp)
        emit messagesArrived(ids, notificationTitle(messages.last()), notificationBody(messages.last()), firstTs,
                             mentioned > 0);
    else
        emit messagesArrived(ids, tr("P2P Chat"),
                     tr("%n message(s) reçu(s) pendant votre absence", nullptr, count)
                         + (mentioned ? tr(", dont %n pour vous", nullptr, mentioned) : QString()),
                     firstTs, mentioned > 0);
}

QStringList Conversation::mentionNames() const
{
    QStringList names{m_store->nickname(), Mentions::Everyone};
    for (const Member &m : m_store->members())
        names << m.nick;
    names.removeDuplicates(); // plusieurs postes d'une même personne
    return names;
}

bool Conversation::mentionsMe(const QJsonObject &msg) const
{
    return Mentions::mentions(Mentions::find(msg.value("x").toString(), mentionNames()), m_store->nickname());
}

bool Conversation::repliesToMe(const QJsonObject &msg) const
{
    const QString quoted = m_node->verifiedReplyTo(msg, false); // appelé pour les messages des autres
    return !quoted.isEmpty() && m_node->isFromMe(quoted);
}

QString Conversation::notificationTitle(const QJsonObject &msg) const
{
    const QString author = Protocol::cleanNick(msg.value("n").toString());
    if (repliesToMe(msg))
        return tr("%1 vous a répondu").arg(author);
    if (mentionsMe(msg))
        return tr("%1 vous a mentionné(e)").arg(author);
    return author;
}

QString Conversation::notificationBody(const QJsonObject &msg)
{
    if (msg.contains("f")) {
        const QString caption = Protocol::Message::caption(msg, true);
        const QString name = Files::sanitizeName(msg.value("f").toObject().value("n").toString());
        return caption.isEmpty() ? tr("📎 %1").arg(name) : tr("📎 %1 — %2").arg(name, caption);
    }
    if (!msg.contains("img"))
        return msg.value("x").toString();
    const QString caption = Protocol::Message::caption(msg, true);
    return caption.isEmpty() ? tr("📷 Image") : tr("📷 %1").arg(caption);
}

void Conversation::updateFileEntry(const QString &fileId)
{
    const GroupNode::FileState s = m_node->fileState(fileId);
    QStringList names;
    for (const QString &onion : s.sources)
        names << memberNick(onion);
    names.sort(Qt::CaseInsensitive);
    m_view->setFileState(fileId, fileEntryState(s.kind), s.received, s.total, names.join(", "));
}

QList<ChatEntry::Reaction> Conversation::reactionSummary(const QString &id) const
{
    QList<ChatEntry::Reaction> out;
    if (id.isEmpty())
        return out;
    for (const Reactions::Summary &s : m_node->reactionSummary(id)) {
        QStringList names;
        for (const QString &onion : s.authors)
            names << (onion.isEmpty() || onion == m_node->ownOnion() ? tr("Vous") : memberNick(onion));
        out.append({s.emoji, int(s.authors.size()), s.mine, names.join(", ")});
    }
    return out;
}

QString Conversation::typingText() const
{
    QStringList names;
    for (const QString &onion : m_node->typingMembers())
        if (!m_store->isMyDevice(onion)) // nous-même, sur un autre poste
            names << memberNick(onion);
    names.removeDuplicates();
    names.sort(Qt::CaseInsensitive);
    if (names.isEmpty())
        return {};
    if (names.size() == 1)
        return tr("%1 écrit…").arg(names.first());
    if (names.size() == 2)
        return tr("%1 et %2 écrivent…").arg(names.at(0), names.at(1));
    return tr("Plusieurs personnes écrivent…");
}

QString Conversation::memberNick(const QString &onion) const
{
    if (m_store->isMyDevice(onion))
        return tr("votre autre poste");
    const QString nick = m_store->nickOf(onion);
    return nick.isEmpty() ? tr("Un membre") : nick;
}

void Conversation::onMessageEdited(const QString &id)
{
    const QJsonObject msg = m_node->storedMessage(id);
    const auto latest = msg.isEmpty() ? std::nullopt : m_node->latestEdit(msg);
    if (!latest)
        return; // message pas (encore) là : appliqué à son arrivée
    const bool mine = msg.value("mine").toBool();
    // Modération : modifié ou supprimé par un administrateur, pas par son auteur
    QString by;
    if (latest->author != msg.value("a").toString())
        by = latest->author == m_node->ownOnion() ? tr("vous") : memberNick(latest->author);
    const QString text = !latest->deleted ? latest->text
                         : by.isEmpty()   ? tr("🚫 Message supprimé")
                                          : tr("🚫 Message supprimé par %1").arg(by);
    QList<QPair<int, int>> spans;
    const QList<Mentions::Span> found = Mentions::find(text, mentionNames());
    for (const Mentions::Span &m : found)
        spans.append({m.start, m.length});
    const bool forMe = !mine && (Mentions::mentions(found, m_store->nickname()) || repliesToMe(msg));
    m_view->applyEdit(id, text, latest->deleted, spans, forMe, by);
    if (id == m_previewId) {
        const QString author = Protocol::cleanNick(msg.value("n").toString());
        m_preview = mine ? tr("Vous : %1").arg(text) : tr("%1 : %2").arg(author, text);
        emit changed();
    }
}
