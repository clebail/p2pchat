// Conversation : parties et tournois de go (cf. gomatch.h, gotournament.h), à part pour alléger conversation.cpp
#include "conversation.h"

#include "gamerecord.h"
#include "protocol.h"

#include <QDateTime>
#include <QLocale>

#include <algorithm>
#include <utility>

bool Conversation::sendGo(const QString &id, const char *kind, const QString &payload)
{
    return !m_node
                ->sendGameRecord(QString::fromLatin1(Go::GameName), id, QString::fromLatin1(kind), payload)
                .isEmpty();
}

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

const Conversation::GoState &Conversation::goState() const
{
    if (!m_go.valid || m_go.revision != m_node->gamesRevision() || m_go.players != m_playersRevision) {
        m_go.revision = m_node->gamesRevision();
        m_go.players = m_playersRevision;
        m_go.records = goRecords();
        m_go.matches = Go::matches(m_go.records);
        m_go.tournaments = Go::tournaments(m_go.records, m_go.matches);
        m_go.matchAt.clear();
        for (int i = 0; i < m_go.matches.size(); ++i)
            m_go.matchAt.insert(m_go.matches[i].id, i);
        m_go.tournamentAt.clear();
        for (int i = 0; i < m_go.tournaments.size(); ++i)
            m_go.tournamentAt.insert(m_go.tournaments[i].id, i);
        m_go.valid = true;
    }
    return m_go;
}

QList<Go::Match> Conversation::goMatches() const
{
    return goState().matches;
}

Go::Match Conversation::goMatch(const QString &id) const
{
    const GoState &go = goState();
    const int i = go.matchAt.value(id, -1);
    return i < 0 ? Go::Match() : go.matches[i];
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
    const QString id = Go::newRoundId(m_node->ownOnion()); // lié à ce poste (cf. Go::roundId)
    const QString payload = Go::encodeChallenge(size, ourColor, opponentPlayer, moveDays);
    return sendGo(id, Go::Kind::Challenge, payload) ? id : QString();
}

bool Conversation::answerGo(const QString &id, bool accept)
{
    const Go::Match m = goMatch(id);
    const QString me = dailyPlayer();
    if (m.status != Go::Match::Status::Proposed || (accept && m.opponent != me)
        || (m.opponent != me && m.challenger != me))
        return false;
    return sendGo(id, accept ? Go::Kind::Accept : Go::Kind::Decline);
}

bool Conversation::playGo(const QString &id, int point)
{
    const Go::Match m = goMatch(id);
    if (m.toMove().isEmpty() || m.toMove() != dailyPlayer() || m.game.check(point) != Go::Game::Error::None)
        return false;
    const int number = int(m.moveIds.size()) + 1;
    return sendGo(id, Go::Kind::Move, Go::encodeMove(number, m.lastMoveId(), m.game.size(), point));
}

bool Conversation::resignGo(const QString &id)
{
    const Go::Match m = goMatch(id);
    if ((m.status != Go::Match::Status::Playing && m.status != Go::Match::Status::Counting)
        || m.colorOf(dailyPlayer()) == Go::Stone::Empty)
        return false;
    return sendGo(id, Go::Kind::Resign, m.lastMoveId());
}

bool Conversation::proposeGoCount(const QString &id, const QSet<int> &dead)
{
    const Go::Match m = goMatch(id);
    if (m.status != Go::Match::Status::Counting || m.colorOf(dailyPlayer()) == Go::Stone::Empty)
        return false;
    for (int p : dead)
        if (p < 0 || p >= m.game.size() * m.game.size() || m.game.at(p) == Go::Stone::Empty)
            return false;
    return sendGo(id, Go::Kind::Dead, Go::encodeDead(m.lastMoveId(), m.game.size(), dead));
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
    return sendGo(id, Go::Kind::Agree, proposalId);
}

bool Conversation::resumeGo(const QString &id)
{
    const Go::Match m = goMatch(id);
    if (m.status != Go::Match::Status::Counting || m.colorOf(dailyPlayer()) == Go::Stone::Empty)
        return false;
    return sendGo(id, Go::Kind::Resume, m.lastMoveId());
}

bool Conversation::claimGoTimeout(const QString &id)
{
    const Go::Match m = goMatch(id);
    QString cite;
    if (!m.timeoutClaim(dailyPlayer(), QDateTime::currentMSecsSinceEpoch(), &cite))
        return false;
    return sendGo(id, Go::Kind::Timeout, cite);
}

QList<Go::Tournament> Conversation::goTournaments() const
{
    return goState().tournaments;
}

Go::Tournament Conversation::goTournament(const QString &id) const
{
    const GoState &go = goState();
    const int i = go.tournamentAt.value(id, -1);
    return i < 0 ? Go::Tournament() : go.tournaments[i];
}

QString Conversation::createGoTournament(const QString &name, int size, int moveDays)
{
    const QString trimmed = name.trimmed();
    if (trimmed.isEmpty() || trimmed.size() > Go::MaxNameLength || !Go::allowedSize(size)
        || !Go::allowedMoveDays(moveDays))
        return {};
    const QString id = Go::newRoundId(m_node->ownOnion()); // lié à ce poste (cf. Go::roundId)
    return sendGo(id, Go::Kind::Tournament, Go::encodeTournament(size, moveDays, trimmed)) ? id : QString();
}

bool Conversation::joinGoTournament(const QString &id, bool join)
{
    const Go::Tournament t = goTournament(id);
    const QString me = dailyPlayer();
    if (t.id.isEmpty() || t.status != Go::Tournament::Status::Open || t.organizer == me
        || t.entrants.contains(me) == join)
        return false;
    return sendGo(id, join ? Go::Kind::Join : Go::Kind::Leave);
}

bool Conversation::startGoTournament(const QString &id)
{
    const Go::Tournament t = goTournament(id);
    if (t.id.isEmpty() || t.status != Go::Tournament::Status::Open || t.organizer != dailyPlayer()
        || t.entrants.size() < Go::MinPlayers)
        return false;
    return sendGo(id, Go::Kind::Start, t.entrants.mid(0, Go::MaxPlayers).join(QLatin1Char(',')));
}

bool Conversation::cancelGoTournament(const QString &id)
{
    const Go::Tournament t = goTournament(id);
    if (t.id.isEmpty() || t.status != Go::Tournament::Status::Open || t.organizer != dailyPlayer())
        return false;
    return sendGo(id, Go::Kind::Cancel);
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
                announce(r.id, goTournamentAnnouncement(goTournament(r.round), r), r.ts);
            continue;
        }
        const Go::Match m = goMatch(r.round);
        if (!m_goAnnounced.contains(r.id))
            announce(r.id, goAnnouncement(m, r), r.ts);
        // Dernière partie d'un tournoi finie : son vainqueur
        if (!m.tournamentId.isEmpty() && m.status == Go::Match::Status::Finished
            && !m_goAnnounced.contains(QStringLiteral("end:") + m.tournamentId)) {
            const Go::Tournament t = goTournament(m.tournamentId);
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
            .arg(t.name, QString::number(t.players.size()), QString::number(t.matchIds.size()));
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
