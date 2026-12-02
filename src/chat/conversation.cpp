#include "conversation.h"

#include "attachment.h"
#include "avatar.h"
#include "crypto.h"
#include "filestore.h"
#include "gamerecord.h"
#include "hazerules.h"
#include "lettro.h"
#include "mentions.h"
#include "notifications.h"
#include "protocol.h"

#include <QDateTime>
#include <QImage>
#include <QLocale>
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
        if (d.worker) { // calcul en cours (au plus quelques secondes) : il lit les règles, il ne doit plus nous trouver
            d.worker->disconnect(this);
            d.worker->wait();
        }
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
    connect(n, &GroupNode::gameRecordAdded, this, &Conversation::onGameRecord);
    connect(n, &GroupNode::stateChanged, this, &Conversation::publishPendingDaily); // réseau prêt ?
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
    connect(m_view, &ChatView::fileRequested, this, [this](const QString &id, ChatView::FileAction action) {
        switch (action) {
        case ChatView::FileAction::Download:
            m_node->download(id);
            break;
        case ChatView::FileAction::Cancel:
            m_node->cancelDownload(id);
            break;
        case ChatView::FileAction::Open:
            emit openFileRequested(id);
            break;
        case ChatView::FileAction::SaveAs:
            emit saveFileRequested(id);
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
        return dot.arg("#e37400") + tr("En attente de la première personne invitée…");
    if (const QString typing = typingText(); !typing.isEmpty())
        return dot.arg("#188038") + QStringLiteral("<i>%1</i>").arg(typing.toHtmlEscaped());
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
        return dot.arg("#9aa0a6") + tr("Personne n'est en ligne");
    if (online.size() == persons.size() && allDirect)
        return dot.arg("#188038") + (persons.size() == 1 ? tr("En ligne") : tr("Tout le monde est en ligne"));
    return dot.arg("#188038") + tr("En ligne : %1").arg(online.join(", "));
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

// État local d'un jeu (cf. GroupStore::gameState) : « <jeu>Started » = « <jour>;<début> » pour le chrono,
// « <jeu>Pending » = « <jour>;<fini à>;<contenu> » pour un résultat qui attend le réseau,
// « <jeu>Progress » = « <jour>;<coups> » pour une partie en cours
QString startedKey(const QString &game)
{
    return game + QStringLiteral("Started");
}

QString progressKey(const QString &game)
{
    return game + QStringLiteral("Progress");
}

QString pendingKey(const QString &game)
{
    return game + QStringLiteral("Pending");
}

std::unique_ptr<Daily::Rules> makeRules(const QString &game, const QString &groupId)
{
    if (game == QLatin1String(Haze::GameName))
        return std::make_unique<Haze::Rules>(groupId);
    if (game == QLatin1String(Lettro::GameName))
        return std::make_unique<Lettro::Rules>(groupId);
    return nullptr;
}

} // namespace

QStringList Conversation::dailyGames()
{
    return {QString::fromLatin1(Haze::GameName), QString::fromLatin1(Lettro::GameName)};
}

Daily::Board *Conversation::daily(const QString &game)
{
    const QString group = m_node->groupId();
    if (group.isEmpty() || !dailyGames().contains(game))
        return nullptr;
    DailyGame &d = m_daily[game];
    if (!d.board || d.groupId != group) {
        if (d.worker) { // il lit les règles qu'on va remplacer : on l'attend (au plus quelques secondes)
            d.worker->disconnect(this);
            d.worker->wait();
            d.worker = nullptr;
        }
        d.board = std::make_unique<Daily::Board>(makeRules(game, group));
        d.groupId = group;
        for (const QJsonObject &r : m_node->gameRecords(game))
            d.board->add(r);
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

void Conversation::onGameRecord(const QJsonObject &record, bool)
{
    const QString game = Games::game(record);
    if (game == QLatin1String(Go::GameName)) {
        if (m_goPending.isEmpty())
            QTimer::singleShot(0, this, &Conversation::announceGo);
        m_goPending << Go::Record{Protocol::Message::id(record), Games::round(record), Games::kind(record),
                                  Games::payload(record), record.value("a").toString(),
                                  m_node->playerOf(record.value("a").toString()),
                                  Protocol::Message::timestamp(record)};
        return;
    }
    if (!dailyGames().contains(game))
        return;
    const auto it = m_daily.find(game);
    if (it != m_daily.end() && it->second.board && it->second.groupId == m_node->groupId())
        it->second.board->add(record);
    // Chargé, rattrapé ou reçu à l'instant : annoncé à sa date dans la conversation (s'il est valable), tant que son
    // jour est de ceux qu'on garde (la série)
    const QDate day = QDate::fromString(Games::round(record), Qt::ISODate);
    const QDate today = Daily::todayUtc(QDateTime::currentMSecsSinceEpoch());
    if (day.isValid() && day <= today && day >= today.addDays(-Daily::StreakDays)) {
        m_daily[game].announce << record;
        prepareDaily(game);
    }
    emit dailyChanged(game);
}

bool Conversation::dailyReady(const QString &game)
{
    Daily::Board *board = daily(game);
    if (!board)
        return false;
    for (const QDate &day : board->neededDays(Daily::todayUtc(QDateTime::currentMSecsSinceEpoch())))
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
    for (const QDate &day : board->neededDays(Daily::todayUtc(QDateTime::currentMSecsSinceEpoch())))
        if (!board->rules().ready(day))
            missing << day;
    if (missing.isEmpty()) {
        announceDaily(game);
        return;
    }
    // Les règles ne sont lues que pour calculer (compute est pur) ; elles vivent tant que nous (cf. ~Conversation)
    const Daily::Rules *rules = &board->rules();
    const QString group = d.groupId;
    auto done = std::make_shared<QList<QPair<QDate, std::any>>>();
    d.worker = QThread::create([missing, rules, done] {
        for (const QDate &day : missing)
            done->append({day, rules->compute(day)});
    });
    connect(d.worker, &QThread::finished, d.worker, &QObject::deleteLater);
    connect(d.worker, &QThread::finished, this, [this, game, done, group] {
        DailyGame &g = m_daily[game];
        g.worker = nullptr;
        if (g.board && g.groupId == group)
            for (const auto &[day, data] : *done)
                g.board->rules().install(day, data);
        prepareDaily(game); // ce qui a pu s'ajouter entre-temps, puis les annonces
        emit dailyChanged(game);
    });
    d.worker->start(QThread::LowPriority);
}

QString Conversation::dailyAnnouncement(const QString &game, const Daily::Result &r) const
{
    const bool me = r.player == dailyPlayer();
    const QString time = formatDuration(r.score.ms);
    if (game == QLatin1String(Haze::GameName))
        return me ? tr("🧩 Vous avez résolu le Haze du jour en %1.").arg(time)
                  : tr("🧩 %1 a résolu le Haze du jour en %2.").arg(memberNick(r.author), time);
    if (game == QLatin1String(Lettro::GameName)) {
        if (!r.score.solved)
            return me ? tr("🔤 Vous n'avez pas trouvé le Lettro du jour.")
                      : tr("🔤 %1 n'a pas trouvé le Lettro du jour.").arg(memberNick(r.author));
        return me ? tr("🔤 Vous avez trouvé le Lettro du jour en %n essai(s).", nullptr, r.score.rank)
                  : tr("🔤 %1 a trouvé le Lettro du jour en %n essai(s).", nullptr, r.score.rank)
                        .arg(memberNick(r.author));
    }
    return {};
}

void Conversation::announceDaily(const QString &game)
{
    Daily::Board *board = daily(game);
    DailyGame &d = m_daily[game];
    if (!board || d.announce.isEmpty())
        return;
    const QList<QJsonObject> pending = std::exchange(d.announce, {});
    for (const QJsonObject &record : pending) {
        const QDate day = QDate::fromString(Games::round(record), Qt::ISODate);
        const QString id = Protocol::Message::id(record);
        if (d.announced.contains(id))
            continue;
        if (!board->rules().ready(day)) {
            d.announce << record; // données pas encore calculées : au prochain passage
            continue;
        }
        for (const Daily::Result &r : board->results(day, dailyPlayerOf())) {
            if (r.id != id)
                continue; // pas valable, ou moins bon qu'un autre résultat de la même personne
            d.announced.insert(id);
            const QString text = dailyAnnouncement(game, r);
            if (!text.isEmpty())
                m_view->addSystem(text, QDateTime::fromMSecsSinceEpoch(r.ts));
        }
    }
}

qint64 Conversation::dailyStartedAt(const QString &game, const QDate &dayUtc) const
{
    const QList<QByteArray> parts = m_store->gameState(startedKey(game)).split(';');
    return parts.size() == 2 && parts[0] == Daily::roundOf(dayUtc).toLatin1() ? parts[1].toLongLong() : 0;
}

void Conversation::startDaily(const QString &game, const QDate &dayUtc, qint64 nowMs)
{
    if (dailyStartedAt(game, dayUtc) == 0) // une partie par jour : celle de la veille est remplacée
        m_store->setGameState(startedKey(game), Daily::roundOf(dayUtc).toLatin1() + ';' + QByteArray::number(nowMs));
}

QString Conversation::dailyProgress(const QString &game, const QDate &dayUtc) const
{
    const QByteArray state = m_store->gameState(progressKey(game));
    const QByteArray prefix = Daily::roundOf(dayUtc).toLatin1() + ';';
    return state.startsWith(prefix) ? QString::fromUtf8(state.mid(prefix.size())) : QString();
}

void Conversation::setDailyProgress(const QString &game, const QDate &dayUtc, const QString &moves)
{
    m_store->setGameState(progressKey(game),
                          moves.isEmpty() ? QByteArray() : Daily::roundOf(dayUtc).toLatin1() + ';' + moves.toUtf8());
}

bool Conversation::dailyPending(const QString &game) const
{
    return !m_store->gameState(pendingKey(game)).isEmpty();
}

void Conversation::publishPendingDaily()
{
    if (m_node->ownOnion().isEmpty())
        return;
    for (const QString &game : dailyGames()) {
        const QByteArray state = m_store->gameState(pendingKey(game));
        if (state.isEmpty())
            continue;
        const int a = int(state.indexOf(';')), b = int(state.indexOf(';', a + 1));
        if (a > 0 && b > a) {
            const QString round = QString::fromLatin1(state.left(a));
            const qint64 finishedAt = state.mid(a + 1, b - a - 1).toLongLong();
            const QString payload = QString::fromUtf8(state.mid(b + 1));
            if (m_node->sendGameRecord(game, round, Daily::ResultKind, payload, finishedAt).isEmpty())
                continue; // réessayé au prochain changement d'état
        }
        m_store->setGameState(pendingKey(game), {}); // publié (ou illisible : abandonné)
        emit dailyChanged(game);
    }
}

bool Conversation::dailyResult(const QString &game, const QDate &dayUtc, QString *payload)
{
    // En attente du réseau
    const QByteArray pending = m_store->gameState(pendingKey(game));
    if (pending.startsWith(Daily::roundOf(dayUtc).toLatin1() + ';')) {
        const int b = int(pending.indexOf(';', pending.indexOf(';') + 1));
        if (b > 0) {
            *payload = QString::fromUtf8(pending.mid(b + 1));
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
        for (const QJsonObject &record : m_node->gameRecords(game))
            if (Protocol::Message::id(record) == r.id) {
                *payload = Games::payload(record);
                return true;
            }
    }
    return false;
}

bool Conversation::submitDaily(const QString &game, const QString &payload)
{
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    const QString round = Daily::roundOf(Daily::todayUtc(now));
    if (!m_node->sendGameRecord(game, round, Daily::ResultKind, payload, now).isEmpty())
        return true;
    m_store->setGameState(pendingKey(game), round.toLatin1() + ';' + QByteArray::number(now) + ';' + payload.toUtf8());
    emit dailyChanged(game);
    return false;
}

// ---------------------------------------------------------------- Go

QList<Go::Record> Conversation::goRecords() const
{
    QList<Go::Record> out;
    for (const QJsonObject &r : m_node->gameRecords(QString::fromLatin1(Go::GameName))) {
        const QString author = r.value("a").toString();
        out << Go::Record{Protocol::Message::id(r), Games::round(r), Games::kind(r), Games::payload(r), author,
                          m_node->playerOf(author), Protocol::Message::timestamp(r)};
    }
    return out;
}

QList<Go::Match> Conversation::goMatches() const
{
    return Go::matches(goRecords());
}

Go::Match Conversation::goMatch(const QString &id) const
{
    return Go::match(goRecords(), id);
}

QString Conversation::goPlayerName(const Go::Match &match, const QString &player) const
{
    return goName(match.authorOf, player);
}

QString Conversation::goPlayerName(const Go::Tournament &tournament, const QString &player) const
{
    return goName(tournament.authorOf, player);
}

QString Conversation::goName(const QHash<QString, QString> &authorOf, const QString &player) const
{
    if (player == dailyPlayer())
        return tr("vous");
    QString onion = authorOf.value(player);
    if (onion.isEmpty()) // pas encore d'enregistrement de sa part (défié) : un de ses postes parmi les membres
        for (const Member &m : m_store->members())
            if (m_node->playerOf(m.onion) == player) {
                onion = m.onion;
                break;
            }
    return memberNick(onion);
}

QList<QPair<QString, QString>> Conversation::goOpponents() const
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

QString Conversation::challengeGo(const QString &opponentPlayer, int size, Go::Stone ourColor, int moveDays)
{
    if (opponentPlayer.isEmpty() || opponentPlayer == dailyPlayer() || !Go::allowedSize(size)
        || !Go::allowedMoveDays(moveDays))
        return {};
    const QString id = QString::fromLatin1(Crypto::randomBytes(8).toHex());
    const QJsonObject r = m_node->sendGameRecord(QString::fromLatin1(Go::GameName), id,
                                                 QString::fromLatin1(Go::Kind::Challenge),
                                                 Go::encodeChallenge(size, ourColor, opponentPlayer, moveDays));
    return r.isEmpty() ? QString() : id;
}

bool Conversation::answerGo(const QString &id, bool accept)
{
    const Go::Match m = goMatch(id);
    const QString me = dailyPlayer();
    if (m.status != Go::Match::Status::Proposed || (accept && m.opponent != me)
        || (m.opponent != me && m.challenger != me))
        return false;
    return !m_node
                ->sendGameRecord(QString::fromLatin1(Go::GameName), id,
                                 QString::fromLatin1(accept ? Go::Kind::Accept : Go::Kind::Decline), QString())
                .isEmpty();
}

bool Conversation::playGo(const QString &id, int point)
{
    const Go::Match m = goMatch(id);
    if (m.toMove().isEmpty() || m.toMove() != dailyPlayer() || m.game.check(point) != Go::Game::Error::None)
        return false;
    const int number = int(m.moveIds.size()) + 1;
    return !m_node
                ->sendGameRecord(QString::fromLatin1(Go::GameName), id, QString::fromLatin1(Go::Kind::Move),
                                 Go::encodeMove(number, m.lastMoveId(), m.game.size(), point))
                .isEmpty();
}

bool Conversation::resignGo(const QString &id)
{
    const Go::Match m = goMatch(id);
    if ((m.status != Go::Match::Status::Playing && m.status != Go::Match::Status::Counting)
        || m.colorOf(dailyPlayer()) == Go::Stone::Empty)
        return false;
    return !m_node
                ->sendGameRecord(QString::fromLatin1(Go::GameName), id, QString::fromLatin1(Go::Kind::Resign),
                                 m.lastMoveId())
                .isEmpty();
}

bool Conversation::proposeGoCount(const QString &id, const QSet<int> &dead)
{
    const Go::Match m = goMatch(id);
    if (m.status != Go::Match::Status::Counting || m.colorOf(dailyPlayer()) == Go::Stone::Empty)
        return false;
    for (int p : dead)
        if (p < 0 || p >= m.game.size() * m.game.size() || m.game.at(p) == Go::Stone::Empty)
            return false;
    return !m_node
                ->sendGameRecord(QString::fromLatin1(Go::GameName), id, QString::fromLatin1(Go::Kind::Dead),
                                 Go::encodeDead(m.lastMoveId(), m.game.size(), dead))
                .isEmpty();
}

bool Conversation::agreeGoCount(const QString &id, const QString &proposalId)
{
    const Go::Match m = goMatch(id);
    const QString me = dailyPlayer();
    if (m.status != Go::Match::Status::Counting || m.colorOf(me) == Go::Stone::Empty)
        return false;
    const auto it = std::find_if(m.proposals.cbegin(), m.proposals.cend(),
                                 [&proposalId](const Go::Match::Proposal &p) { return p.id == proposalId; });
    if (it == m.proposals.cend() || it->player == me)
        return false;
    return !m_node
                ->sendGameRecord(QString::fromLatin1(Go::GameName), id, QString::fromLatin1(Go::Kind::Agree),
                                 proposalId)
                .isEmpty();
}

bool Conversation::resumeGo(const QString &id)
{
    const Go::Match m = goMatch(id);
    if (m.status != Go::Match::Status::Counting || m.colorOf(dailyPlayer()) == Go::Stone::Empty)
        return false;
    return !m_node
                ->sendGameRecord(QString::fromLatin1(Go::GameName), id, QString::fromLatin1(Go::Kind::Resume),
                                 m.lastMoveId())
                .isEmpty();
}

bool Conversation::claimGoTimeout(const QString &id)
{
    const Go::Match m = goMatch(id);
    QString cite;
    if (!m.timeoutClaim(dailyPlayer(), QDateTime::currentMSecsSinceEpoch(), &cite))
        return false;
    return !m_node
                ->sendGameRecord(QString::fromLatin1(Go::GameName), id, QString::fromLatin1(Go::Kind::Timeout), cite)
                .isEmpty();
}

QList<Go::Tournament> Conversation::goTournaments() const
{
    return Go::tournaments(goRecords());
}

Go::Tournament Conversation::goTournament(const QString &id) const
{
    return Go::tournament(goRecords(), id);
}

QString Conversation::createGoTournament(const QString &name, int size, int moveDays)
{
    const QString trimmed = name.trimmed();
    if (trimmed.isEmpty() || trimmed.size() > Go::MaxNameLength || !Go::allowedSize(size)
        || !Go::allowedMoveDays(moveDays))
        return {};
    const QString id = QString::fromLatin1(Crypto::randomBytes(8).toHex());
    const QJsonObject r = m_node->sendGameRecord(QString::fromLatin1(Go::GameName), id,
                                                 QString::fromLatin1(Go::Kind::Tournament),
                                                 Go::encodeTournament(size, moveDays, trimmed));
    return r.isEmpty() ? QString() : id;
}

bool Conversation::joinGoTournament(const QString &id, bool join)
{
    const Go::Tournament t = goTournament(id);
    const QString me = dailyPlayer();
    if (t.id.isEmpty() || t.status != Go::Tournament::Status::Open || t.organizer == me
        || t.entrants.contains(me) == join)
        return false;
    return !m_node
                ->sendGameRecord(QString::fromLatin1(Go::GameName), id,
                                 QString::fromLatin1(join ? Go::Kind::Join : Go::Kind::Leave), QString())
                .isEmpty();
}

bool Conversation::startGoTournament(const QString &id)
{
    const Go::Tournament t = goTournament(id);
    if (t.id.isEmpty() || t.status != Go::Tournament::Status::Open || t.organizer != dailyPlayer()
        || t.entrants.size() < Go::MinPlayers)
        return false;
    return !m_node
                ->sendGameRecord(QString::fromLatin1(Go::GameName), id, QString::fromLatin1(Go::Kind::Start),
                                 t.entrants.mid(0, Go::MaxPlayers).join(QLatin1Char(',')))
                .isEmpty();
}

bool Conversation::cancelGoTournament(const QString &id)
{
    const Go::Tournament t = goTournament(id);
    if (t.id.isEmpty() || t.status != Go::Tournament::Status::Open || t.organizer != dailyPlayer())
        return false;
    return !m_node
                ->sendGameRecord(QString::fromLatin1(Go::GameName), id, QString::fromLatin1(Go::Kind::Cancel),
                                 QString())
                .isEmpty();
}

QString Conversation::formatPoints(int halves)
{
    return halves % 2 == 0 ? QLocale().toString(halves / 2) : QLocale().toString(halves / 2.0, 'f', 1);
}

void Conversation::announceGo()
{
    const QList<Go::Record> pending = std::exchange(m_goPending, {});
    if (pending.isEmpty())
        return;
    const QList<Go::Record> records = goRecords();
    QHash<QString, Go::Match> matches; // une reconstitution par partie
    std::optional<QList<Go::Tournament>> tournaments; // calculés à la première demande
    auto tournament = [&](const QString &id) {
        if (!tournaments)
            tournaments = Go::tournaments(records);
        for (const Go::Tournament &t : *tournaments)
            if (t.id == id)
                return t;
        return Go::Tournament();
    };
    auto announce = [this](const QString &key, const QString &text, qint64 ts) {
        if (text.isEmpty() || m_goAnnounced.contains(key))
            return;
        m_goAnnounced.insert(key);
        m_view->addSystem(text, QDateTime::fromMSecsSinceEpoch(ts));
    };
    QStringList changed;
    for (const Go::Record &r : pending) {
        if (!changed.contains(r.round))
            changed << r.round;
        if (r.kind == QLatin1String(Go::Kind::Tournament) || r.kind == QLatin1String(Go::Kind::Start)
            || r.kind == QLatin1String(Go::Kind::Cancel)) {
            if (!m_goAnnounced.contains(r.id))
                announce(r.id, goTournamentAnnouncement(tournament(r.round), r), r.ts);
            continue;
        }
        if (!matches.contains(r.round))
            matches.insert(r.round, Go::match(records, r.round));
        const Go::Match &m = matches[r.round];
        if (!m_goAnnounced.contains(r.id))
            announce(r.id, goAnnouncement(m, r), r.ts);
        // Dernière partie d'un tournoi finie : son vainqueur
        if (!m.tournamentId.isEmpty() && m.status == Go::Match::Status::Finished
            && !m_goAnnounced.contains(QStringLiteral("end:") + m.tournamentId)) {
            const Go::Tournament t = tournament(m.tournamentId);
            if (t.status == Go::Tournament::Status::Finished)
                announce(QStringLiteral("end:") + t.id, goTournamentEnd(t), t.finished);
        }
    }
    for (const QString &id : changed)
        emit goChanged(id);
}

QString Conversation::goTournamentAnnouncement(const Go::Tournament &t, const Go::Record &r) const
{
    if (t.id.isEmpty() || r.player != t.organizer)
        return {};
    const QString me = dailyPlayer();
    const QString size = QStringLiteral("%1×%1").arg(t.size);
    if (r.kind == QLatin1String(Go::Kind::Tournament))
        return t.organizer == me
                   ? tr("⚫ Vous organisez le tournoi de go « %1 » (%2) : les membres peuvent s'inscrire depuis 🎲.")
                         .arg(t.name, size)
                   : tr("⚫ %1 organise le tournoi de go « %2 » (%3) : inscrivez-vous depuis 🎲.")
                         .arg(goPlayerName(t, t.organizer), t.name, size);
    if (r.kind == QLatin1String(Go::Kind::Start) && !t.players.isEmpty())
        return tr("⚫ Le tournoi de go « %1 » commence : %2 joueurs, %3 parties, toutes en même temps.")
            .arg(t.name)
            .arg(t.players.size())
            .arg(t.matchIds.size());
    if (r.kind == QLatin1String(Go::Kind::Cancel) && t.status == Go::Tournament::Status::Cancelled)
        return tr("⚫ Le tournoi de go « %1 » est annulé.").arg(t.name);
    return {};
}

QString Conversation::goTournamentEnd(const Go::Tournament &t) const
{
    if (t.winners.isEmpty() || t.standings.isEmpty())
        return {};
    const int wins = t.standings.first().points;
    if (t.winners.size() == 1)
        return t.winners.first() == dailyPlayer()
                   ? tr("⚫ Tournoi de go « %1 » fini : vous le gagnez, avec %n victoire(s) !", nullptr, wins).arg(t.name)
                   : tr("⚫ Tournoi de go « %1 » fini : %2 le gagne, avec %n victoire(s).", nullptr, wins)
                         .arg(t.name, goPlayerName(t, t.winners.first()));
    QStringList names;
    for (const QString &w : t.winners)
        names << goPlayerName(t, w);
    return tr("⚫ Tournoi de go « %1 » fini : ex æquo entre %2, avec %n victoire(s).", nullptr, wins)
        .arg(t.name, names.join(QStringLiteral(", ")));
}

QString Conversation::goAnnouncement(const Go::Match &m, const Go::Record &r) const
{
    if (m.id.isEmpty())
        return {};
    const QString me = dailyPlayer();
    auto name = [this, &m](const QString &player) { return goPlayerName(m, player); };
    const QString size = QStringLiteral("%1×%1").arg(m.game.size());
    if (r.kind == QLatin1String(Go::Kind::Challenge) && r.id == m.challengeId) {
        if (m.challenger == me)
            return tr("⚫ Vous défiez %1 au go (%2).").arg(name(m.opponent), size);
        if (m.opponent == me)
            return tr("⚫ %1 vous défie au go (%2).").arg(name(m.challenger), size);
        return tr("⚫ %1 défie %2 au go (%3).").arg(name(m.challenger), name(m.opponent), size);
    }
    if (r.kind == QLatin1String(Go::Kind::Accept) && m.status != Go::Match::Status::Proposed
        && m.status != Go::Match::Status::Declined && r.player == m.opponent)
        return tr("⚫ La partie de go commence : %1 avec les noirs, %2 avec les blancs.")
            .arg(name(m.black), name(m.white));
    if (r.kind == QLatin1String(Go::Kind::Decline) && m.status == Go::Match::Status::Declined) {
        if (r.player == m.challenger)
            return m.challenger == me ? tr("⚫ Vous retirez votre défi de go.")
                                      : tr("⚫ %1 retire son défi de go.").arg(name(m.challenger));
        if (r.player == m.opponent)
            return m.opponent == me     ? tr("⚫ Vous déclinez le défi de go de %1.").arg(name(m.challenger))
                   : m.challenger == me ? tr("⚫ %1 décline votre défi de go.").arg(name(m.opponent))
                                        : tr("⚫ %1 décline le défi de go de %2.").arg(name(m.opponent), name(m.challenger));
    }
    if (r.kind == QLatin1String(Go::Kind::Resign) && r.id == m.endId) {
        const QString loser = m.playerOf(m.loser), winner = m.playerOf(m.winner());
        if (loser == me)
            return tr("⚫ Vous abandonnez la partie de go : %1 gagne.").arg(name(winner));
        if (winner == me)
            return tr("⚫ %1 abandonne la partie de go : vous gagnez.").arg(name(loser));
        return tr("⚫ %1 abandonne la partie de go : %2 gagne.").arg(name(loser), name(winner));
    }
    if (r.kind == QLatin1String(Go::Kind::Timeout) && r.id == m.endId && m.end == Go::Match::End::Timeout) {
        const QString loser = m.playerOf(m.loser), winner = m.playerOf(m.winner());
        if (loser == me)
            return tr("⚫ Délai dépassé : vous perdez la partie de go contre %1.").arg(name(winner));
        if (winner == me)
            return tr("⚫ Délai dépassé : %1 n'a pas joué à temps, vous gagnez la partie de go.").arg(name(loser));
        return tr("⚫ Délai dépassé : %1 n'a pas joué à temps, %2 gagne la partie de go.").arg(name(loser), name(winner));
    }
    if ((r.kind == QLatin1String(Go::Kind::Agree) || r.kind == QLatin1String(Go::Kind::Timeout)) && r.id == m.endId
        && m.end == Go::Match::End::Count) {
        const QString winner = m.playerOf(m.winner());
        const QString score = tr("⚫ %1, ⚪ %2").arg(formatPoints(m.score.black), formatPoints(m.score.white));
        const QString margin = formatPoints(m.score.marginHalves());
        if (winner == me)
            return tr("⚫ Partie de go finie : vous gagnez de %1 points (%2).").arg(margin, score);
        if (m.colorOf(me) != Go::Stone::Empty)
            return tr("⚫ Partie de go finie : %1 gagne de %2 points (%3).").arg(name(winner), margin, score);
        return tr("⚫ Partie de go finie : %1 gagne contre %2 de %3 points (%4).")
            .arg(name(winner), name(m.playerOf(Go::opponent(m.winner()))), margin, score);
    }
    if (r.kind == QLatin1String(Go::Kind::Resume) && m.moveIds.contains(r.payload)
        && !(m.end == Go::Match::End::Count && m.lastMoveId() == r.payload))
        return r.player == me ? tr("⚫ Vous reprenez la partie de go : pas d'accord sur le décompte.")
                              : tr("⚫ %1 reprend la partie de go : pas d'accord sur le décompte.").arg(name(r.player));
    // Seconde passe de suite (même si la partie a repris depuis : retrouvée au redémarrage) ; une reprise remet les
    // passes à zéro, d'où une suite de passes de longueur paire
    const int at = int(m.moveIds.indexOf(r.id));
    int passes = 0;
    for (int i = at; i >= 0 && m.game.moves().value(i, 0) == Go::Pass; --i)
        ++passes;
    if (r.kind == QLatin1String(Go::Kind::Move) && passes >= 2 && passes % 2 == 0)
        return tr("⚫ Partie de go entre %1 et %2 : deux passes de suite, place au décompte.")
            .arg(name(m.black), name(m.white));
    return {};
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
    const qint64 ms = qint64(msg.value("ts").toDouble());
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
