#include "gomatch.h"

#include "gotournament.h"

#include <QCryptographicHash>
#include <QMap>
#include <QRandomGenerator>

#include <algorithm>

namespace Go {

QString roundId(const QString &creatorOnion, const QString &nonce)
{
    QByteArray bytes("p2pchat-go-round");
    bytes += '\0' + creatorOnion.toUtf8() + '\0' + nonce.toUtf8();
    const QByteArray digest = QCryptographicHash::hash(bytes, QCryptographicHash::Sha256);
    return nonce + QString::fromLatin1(digest.left((RoundIdLength - 8) / 2).toHex());
}

QString newRoundId(const QString &creatorOnion)
{
    return roundId(creatorOnion,
                   QStringLiteral("%1").arg(QRandomGenerator::system()->generate(), 8, 16, QLatin1Char('0')));
}

bool createdBy(const QString &round, const QString &creatorOnion)
{
    return round.size() == RoundIdLength && !creatorOnion.isEmpty() && roundId(creatorOnion, round.left(8)) == round;
}

bool allowedSize(int size)
{
    return size == 9 || size == 13 || size == 19;
}

bool allowedMoveDays(int days)
{
    return days == 1 || days == 3 || days == 7;
}

QString encodeChallenge(int size, Stone challengerColor, const QString &opponent, int moveDays)
{
    return QStringLiteral("%1;%2;%3;%4")
        .arg(size)
        .arg(challengerColor == Stone::White ? QLatin1Char('w') : QLatin1Char('b'))
        .arg(moveDays)
        .arg(opponent);
}

bool decodeChallenge(const QString &payload, int *size, Stone *challengerColor, QString *opponent, int *moveDays)
{
    const QStringList parts = payload.split(QLatin1Char(';'));
    if (parts.size() != 4 || parts[3].isEmpty())
        return false;
    bool ok = false, daysOk = false;
    *size = parts[0].toInt(&ok);
    const int days = parts[2].toInt(&daysOk);
    if (!ok || !allowedSize(*size) || (parts[1] != QLatin1String("b") && parts[1] != QLatin1String("w"))
        || !daysOk || !allowedMoveDays(days))
        return false;
    *challengerColor = parts[1] == QLatin1String("w") ? Stone::White : Stone::Black;
    *opponent = parts[3];
    if (moveDays)
        *moveDays = days;
    return true;
}

QString encodeMove(int number, const QString &previousId, int size, int point)
{
    return QStringLiteral("%1;%2;%3").arg(number).arg(previousId, pointToText(size, point));
}

bool decodeMove(const QString &payload, int size, int *number, QString *previousId, int *point)
{
    const QStringList parts = payload.split(QLatin1Char(';'));
    if (parts.size() != 3)
        return false;
    bool ok = false;
    *number = parts[0].toInt(&ok);
    if (!ok || *number < 1 || *number > MaxMoves || (*number == 1) != parts[1].isEmpty())
        return false;
    *previousId = parts[1];
    *point = pointFromText(size, parts[2], &ok);
    return ok;
}

Stone Match::colorOf(const QString &player) const
{
    return player.isEmpty() ? Stone::Empty : player == black ? Stone::Black : player == white ? Stone::White : Stone::Empty;
}

QString encodeDead(const QString &passId, int size, const QSet<int> &dead)
{
    QList<int> points(dead.cbegin(), dead.cend());
    std::sort(points.begin(), points.end());
    QStringList texts;
    for (int p : points)
        texts << pointToText(size, p);
    return passId + QLatin1Char(';') + texts.join(QLatin1Char(','));
}

bool decodeDead(const QString &payload, int size, QString *passId, QSet<int> *dead)
{
    const int sep = int(payload.indexOf(QLatin1Char(';')));
    if (sep <= 0)
        return false;
    *passId = payload.left(sep);
    dead->clear();
    for (const QString &t : payload.mid(sep + 1).split(QLatin1Char(','), Qt::SkipEmptyParts)) {
        bool ok = false;
        const int p = pointFromText(size, t, &ok);
        if (!ok || p == Pass)
            return false;
        dead->insert(p);
    }
    return true;
}

const Match::Proposal *Match::latestProposal(const QString &player) const
{
    for (int i = int(proposals.size()) - 1; i >= 0; --i)
        if (proposals[i].player == player)
            return &proposals[i];
    return nullptr;
}

Stone Match::winner() const
{
    if (status != Status::Finished)
        return Stone::Empty;
    return end == End::Count ? score.winner() : end != End::None ? Go::opponent(loser) : Stone::Empty;
}

bool Match::timeoutClaim(const QString &player, qint64 nowMs, QString *cite) const
{
    const Stone color = colorOf(player);
    const qint64 limit = moveDays * DayMs;
    if (color == Stone::Empty)
        return false;
    if (status == Status::Playing) {
        if (game.toPlay() == color || nowMs - waitingSince <= limit)
            return false;
        *cite = lastMoveId();
        return true;
    }
    if (status == Status::Counting) {
        const Proposal *ours = latestProposal(player);
        const Proposal *theirs = latestProposal(playerOf(Go::opponent(color)));
        if (!ours || (theirs && theirs->ts > ours->ts) || nowMs - ours->ts <= limit)
            return false;
        *cite = ours->id;
        return true;
    }
    return false;
}

namespace {

struct Move
{
    const Record *record;
    int number;
    int point;
    QString previous;
};

// Les pierres mortes proposées sont-elles toutes des pierres ?
bool stones(const Game &game, const QSet<int> &dead)
{
    for (int p : dead)
        if (p < 0 || p >= game.size() * game.size() || game.at(p) == Stone::Empty)
            return false;
    return true;
}

// La plus longue suite de coups légaux à partir de previous (à égalité : le plus petit identifiant d'abord), en
// reprenant après les doubles passes de resumable. La partie n'est copiée qu'aux embranchements.
QList<const Move *> longest(const QHash<QString, QList<const Move *>> &children, const QSet<QString> &resumable,
                            QString previous, Game game, int number)
{
    QList<const Move *> chain;
    for (;;) {
        if (game.over() && resumable.contains(previous))
            game.resume();
        QList<const Move *> legal;
        for (const Move *m : children.value(previous))
            if (m->number == number && game.check(m->point) == Game::Error::None)
                legal << m;
        if (legal.isEmpty())
            return chain;
        if (legal.size() == 1) {
            game.play(legal[0]->point);
            chain << legal[0];
            previous = legal[0]->record->id;
            ++number;
            continue;
        }
        QList<const Move *> best;
        for (const Move *m : legal) { // déjà triés par identifiant : à égalité, le premier reste
            Game branch = game;
            branch.play(m->point);
            QList<const Move *> c{m};
            c += longest(children, resumable, m->record->id, branch, number + 1);
            if (c.size() > best.size())
                best = c;
        }
        return chain + best;
    }
}

// Les parties après les count premiers coups de chain, pour chaque count voulu : un seul rejeu, quel que soit le
// nombre d'enregistrements qui citent ces positions (les copies partagent leurs données tant qu'elles ne changent pas)
QHash<int, Game> positions(const QList<const Move *> &chain, int size, const QSet<int> &wanted)
{
    QHash<int, Game> out;
    Game game(size);
    if (wanted.contains(0))
        out.insert(0, game);
    for (int i = 0; i < chain.size() && out.size() < wanted.size(); ++i) {
        if (game.over())
            game.resume();
        game.play(chain[i]->point);
        if (wanted.contains(i + 1))
            out.insert(i + 1, game);
    }
    return out;
}

Match build(const QString &id, const QList<const Record *> &records, const Setup *setup)
{
    Match match;
    // Le défi : le plus petit identifiant parmi les valables (sauf partie de tournoi : tout est déjà fixé)
    const Record *challenge = nullptr;
    int size = setup ? setup->size : DefaultSize;
    Stone color = Stone::Black;
    QString opponent = setup ? setup->white : QString();
    int days = setup ? setup->moveDays : DefaultMoveDays;
    for (const Record *r : setup ? QList<const Record *>() : records) {
        int s = 0, d = 0;
        Stone c = Stone::Black;
        QString o;
        if (r->kind == QLatin1String(Kind::Challenge) && decodeChallenge(r->payload, &s, &c, &o, &d)
            && o != r->player && createdBy(id, r->author) && (!challenge || r->id < challenge->id)) {
            challenge = r;
            size = s;
            color = c;
            opponent = o;
            days = d;
        }
    }
    if (!challenge && !setup)
        return match;
    match.id = id;
    match.challengeId = challenge ? challenge->id : QString();
    match.tournamentId = setup ? setup->tournamentId : QString();
    match.created = match.updated = challenge ? challenge->ts : setup->startedAt;
    match.challenger = challenge ? challenge->player : setup->black;
    match.opponent = opponent;
    match.black = color == Stone::Black ? match.challenger : opponent;
    match.white = color == Stone::Black ? opponent : match.challenger;
    match.game = Game(size);
    match.moveDays = days;
    const qint64 limit = days * DayMs;

    QHash<QString, qint64> authorTs;
    auto retain = [&match, &authorTs](const Record *r) {
        match.updated = qMax(match.updated, r->ts);
        if (!authorTs.contains(r->player) || r->ts >= authorTs.value(r->player)) {
            authorTs.insert(r->player, r->ts);
            match.authorOf.insert(r->player, r->author);
        }
    };
    if (challenge)
        retain(challenge);

    bool accepted = setup != nullptr, declined = false;
    qint64 acceptedAt = setup ? setup->startedAt : 0; // la première acceptation : début du délai du premier coup
    for (const Record *r : setup ? QList<const Record *>() : records) {
        if (r->kind == QLatin1String(Kind::Accept) && r->player == match.opponent) {
            acceptedAt = accepted ? qMin(acceptedAt, r->ts) : r->ts;
            accepted = true;
            retain(r);
        } else if (r->kind == QLatin1String(Kind::Decline)
                   && (r->player == match.opponent || r->player == match.challenger)) {
            declined = true;
            retain(r);
        }
    }
    // Une acceptation l'emporte sur un retrait croisé : l'ordre d'arrivée n'est pas le même pour tous
    match.status = accepted ? Match::Status::Playing : declined ? Match::Status::Declined : Match::Status::Proposed;
    if (!accepted)
        return match;

    // Coups : de la bonne couleur (Noir les impairs), rangés sous le coup qu'ils citent
    std::vector<Move> moves;
    for (const Record *r : records) {
        Move m{r, 0, Pass, {}};
        if (r->kind != QLatin1String(Kind::Move) || !decodeMove(r->payload, size, &m.number, &m.previous, &m.point))
            continue;
        if (r->player != (m.number % 2 == 1 ? match.black : match.white))
            continue;
        moves.push_back(m);
    }
    QHash<QString, QList<const Move *>> children;
    for (const Move &m : moves)
        children[m.previous] << &m;
    for (QList<const Move *> &list : children)
        std::sort(list.begin(), list.end(),
                  [](const Move *a, const Move *b) { return a->record->id < b->record->id; });

    // Décomptes proposés, et acceptés par l'adversaire (une passe acceptée ne se reprend plus)
    QHash<QString, const Record *> proposals; // id -> proposition
    QHash<QString, QPair<QString, QSet<int>>> decoded; // id -> (passe citée, pierres mortes)
    for (const Record *r : records) {
        QString pass;
        QSet<int> dead;
        if (r->kind == QLatin1String(Kind::Dead) && match.colorOf(r->player) != Stone::Empty
            && decodeDead(r->payload, size, &pass, &dead)) {
            proposals.insert(r->id, r);
            decoded.insert(r->id, {pass, dead});
        }
    }
    QList<QPair<const Record *, const Record *>> agreements; // (accord, proposition)
    QSet<QString> agreedPasses;
    for (const Record *r : records) {
        const Record *p = proposals.value(r->payload);
        if (r->kind == QLatin1String(Kind::Agree) && p && match.colorOf(r->player) != Stone::Empty
            && r->player != p->player) {
            agreements.append(qMakePair(r, p));
            agreedPasses.insert(decoded.value(p->id).first);
        }
    }
    QHash<QString, const Record *> resumes; // passe -> reprise (la plus petite)
    for (const Record *r : records)
        if (r->kind == QLatin1String(Kind::Resume) && match.colorOf(r->player) != Stone::Empty
            && !agreedPasses.contains(r->payload)
            && (!resumes.contains(r->payload) || r->id < resumes.value(r->payload)->id))
            resumes.insert(r->payload, r);
    const QSet<QString> resumable(resumes.keyBegin(), resumes.keyEnd());

    QList<const Move *> chain = longest(children, resumable, QString(), Game(size), 1);
    QHash<QString, int> position; // id d'un coup -> nombre de coups jusqu'à lui compris
    for (int i = 0; i < chain.size(); ++i)
        position.insert(chain[i]->record->id, i + 1);
    auto replay = [&chain, size](int count) {
        Game game(size);
        for (int i = 0; i < count; ++i) {
            if (game.over())
                game.resume();
            game.play(chain[i]->point);
        }
        return game;
    };

    // Début du délai du coup qui suit les count premiers : le coup d'avant (ou sa reprise), ou l'acceptation
    auto waitingSince = [&](int count) {
        if (count == 0)
            return acceptedAt;
        const Record *move = chain[count - 1]->record;
        const Record *resume = resumes.value(move->id);
        return resume ? qMax(move->ts, resume->ts) : move->ts;
    };

    // Positions citées par les accords et les réclamations au temps
    QSet<int> wanted;
    for (const auto &a : agreements)
        wanted.insert(position.value(decoded.value(a.second->id).first, -1));
    for (const Record *r : records) {
        if (r->kind != QLatin1String(Kind::Timeout) || match.colorOf(r->player) == Stone::Empty)
            continue;
        if (proposals.contains(r->payload))
            wanted.insert(position.value(decoded.value(r->payload).first, -1));
        else
            wanted.insert(r->payload.isEmpty() ? 0 : position.value(r->payload, -1));
    }
    wanted.remove(-1);
    const QHash<int, Game> games = positions(chain, size, wanted);
    // Pour chaque passe : la proposition la plus récente de chaque joueur (une proposition a-t-elle eu réponse ?)
    QHash<QString, QHash<QString, qint64>> latestByPass;
    for (auto it = proposals.cbegin(); it != proposals.cend(); ++it) {
        QHash<QString, qint64> &latest = latestByPass[decoded.value(it.key()).first];
        const Record *p = it.value();
        if (!latest.contains(p->player) || latest.value(p->player) < p->ts)
            latest.insert(p->player, p->ts);
    }

    // Fin : la plus tôt dans la partie retenue (abandon, temps dépassé, ou décompte accepté)
    const Record *ending = nullptr;
    int endAt = 0;
    Match::End end = Match::End::None;
    const Record *agreedProposal = nullptr;
    auto consider = [&](const Record *r, int at, Match::End kind, const Record *proposal) {
        if (!ending || at < endAt || (at == endAt && r->id < ending->id)) {
            ending = r;
            endAt = at;
            end = kind;
            agreedProposal = proposal;
        }
    };
    for (const Record *r : records) {
        if (r->kind != QLatin1String(Kind::Resign) || match.colorOf(r->player) == Stone::Empty)
            continue;
        if (!r->payload.isEmpty() && !position.contains(r->payload))
            continue; // cite un coup écarté
        consider(r, r->payload.isEmpty() ? 0 : position.value(r->payload), Match::End::Resign, nullptr);
    }
    for (const auto &a : agreements) { // QPair : pas de décomposition en Qt 5
        const QPair<QString, QSet<int>> d = decoded.value(a.second->id);
        const int at = position.value(d.first, -1);
        if (at < 0)
            continue;
        const Game game = games.value(at);
        if (game.over() && stones(game, d.second))
            consider(a.first, at, Match::End::Count, a.second);
    }
    for (const Record *r : records) {
        const Stone claimant = match.colorOf(r->player);
        if (r->kind != QLatin1String(Kind::Timeout) || claimant == Stone::Empty)
            continue;
        if (const Record *proposal = proposals.value(r->payload)) {
            // Au décompte : notre proposition, sans réponse dans le délai
            const QPair<QString, QSet<int>> d = decoded.value(proposal->id);
            const int at = position.value(d.first, -1);
            if (proposal->player != r->player || at < 0 || resumable.contains(d.first) || r->ts - proposal->ts <= limit)
                continue;
            bool answered = false;
            const QHash<QString, qint64> latest = latestByPass.value(d.first);
            for (auto it = latest.cbegin(); it != latest.cend(); ++it)
                answered = answered || (it.key() != r->player && it.value() > proposal->ts);
            const Game game = games.value(at);
            if (!answered && game.over() && stones(game, d.second))
                consider(r, at, Match::End::Count, proposal);
            continue;
        }
        // En jeu : l'adversaire avait à jouer après le coup cité, et ne l'a pas fait dans le délai
        const int at = r->payload.isEmpty() ? 0 : position.value(r->payload, -1);
        if (at < 0)
            continue;
        const Game game = games.value(at);
        if ((game.over() && !resumable.contains(r->payload)) || game.toPlay() == claimant)
            continue;
        const qint64 since = waitingSince(at);
        if (r->ts - since <= limit)
            continue;
        if (chain.size() > at && (chain[at]->record->ts - since <= limit || chain.size() > at + 1))
            continue; // joué à temps, ou le réclamant a lui-même rejoué depuis
        consider(r, at, Match::End::Timeout, nullptr);
    }
    if (ending)
        chain = chain.mid(0, endAt);

    match.game = replay(int(chain.size()));
    for (const Move *m : chain) {
        match.moveIds << m->record->id;
        match.moveTimes << m->record->ts;
        retain(m->record);
        if (const Record *r = resumes.value(m->record->id))
            retain(r);
    }
    if (!ending && match.game.over() && resumable.contains(match.lastMoveId()))
        match.game.resume(); // reprise demandée, pas encore de coup après
    if (ending) {
        match.status = Match::Status::Finished;
        match.end = end;
        match.endId = ending->id;
        retain(ending);
        if (end == Match::End::Resign) {
            match.loser = match.colorOf(ending->player);
        } else if (end == Match::End::Timeout) {
            match.loser = Go::opponent(match.colorOf(ending->player));
        } else {
            match.dead = decoded.value(agreedProposal->id).second;
            match.score = match.game.score(match.dead);
            retain(agreedProposal);
        }
    } else if (!match.game.over()) {
        match.waitingSince = waitingSince(int(chain.size()));
    } else {
        match.status = Match::Status::Counting;
        const QString tip = match.lastMoveId();
        for (auto it = proposals.cbegin(); it != proposals.cend(); ++it) {
            const QPair<QString, QSet<int>> d = decoded.value(it.key());
            if (d.first == tip && stones(match.game, d.second)) {
                match.proposals.append(Match::Proposal{it.key(), it.value()->player, d.second, it.value()->ts});
                retain(it.value());
            }
        }
        std::sort(match.proposals.begin(), match.proposals.end(), [](const auto &a, const auto &b) {
            return a.ts != b.ts ? a.ts < b.ts : a.id < b.id;
        });
    }
    return match;
}

} // namespace

QList<Match> matches(const QList<Record> &records)
{
    const QHash<QString, Setup> setups = tournamentSetups(records);
    QMap<QString, QList<const Record *>> byRound; // ordre fixe : le résultat ne dépend pas de l'ordre d'arrivée
    for (const Record &r : records)
        if (!r.round.isEmpty() && !r.player.isEmpty())
            byRound[r.round] << &r;
    for (auto it = setups.cbegin(); it != setups.cend(); ++it)
        byRound[it.key()]; // pas encore d'enregistrement : la partie existe quand même
    QList<Match> out;
    for (auto it = byRound.cbegin(); it != byRound.cend(); ++it) {
        const auto setup = setups.constFind(it.key());
        if (setup == setups.cend() && it.key().contains(QLatin1Char(':')))
            continue; // forme d'une partie de tournoi, sans tournoi lancé : ignorée
        Match m = build(it.key(), it.value(), setup == setups.cend() ? nullptr : &*setup);
        if (!m.id.isEmpty())
            out << m;
    }
    std::stable_sort(out.begin(), out.end(), [](const Match &a, const Match &b) { return a.updated > b.updated; });
    return out;
}

Match match(const QList<Record> &records, const QString &id)
{
    if (id.isEmpty())
        return {};
    QList<const Record *> mine;
    for (const Record &r : records)
        if (r.round == id && !r.player.isEmpty())
            mine << &r;
    if (id.contains(QLatin1Char(':'))) { // partie de tournoi
        const QHash<QString, Setup> setups = tournamentSetups(records);
        const auto setup = setups.constFind(id);
        return setup == setups.cend() ? Match() : build(id, mine, &*setup);
    }
    return build(id, mine, nullptr);
}

} // namespace Go
