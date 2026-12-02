#include "gotournament.h"

#include <QMap>
#include <QSet>

#include <algorithm>

namespace Go {

QString encodeTournament(int size, int moveDays, const QString &name)
{
    return QStringLiteral("%1;%2;%3").arg(size).arg(moveDays).arg(name.trimmed());
}

bool decodeTournament(const QString &payload, int *size, int *moveDays, QString *name)
{
    const int a = int(payload.indexOf(QLatin1Char(';'))), b = int(payload.indexOf(QLatin1Char(';'), a + 1));
    if (a <= 0 || b <= a)
        return false;
    bool sizeOk = false, daysOk = false;
    *size = payload.left(a).toInt(&sizeOk);
    *moveDays = payload.mid(a + 1, b - a - 1).toInt(&daysOk);
    *name = payload.mid(b + 1);
    return sizeOk && daysOk && allowedSize(*size) && allowedMoveDays(*moveDays) && !name->isEmpty()
           && name->size() <= MaxNameLength && name->trimmed() == *name;
}

QString tournamentMatchId(const QString &tournamentId, int first, int second)
{
    return QStringLiteral("%1:%2:%3").arg(tournamentId).arg(first).arg(second);
}

namespace {

bool before(const Record *a, const Record *b)
{
    return a->ts != b->ts ? a->ts < b->ts : a->id < b->id;
}

// Les tournois tels que les enregistrements les décrivent (sans classement)
QMap<QString, Tournament> parse(const QList<Record> &records)
{
    QMap<QString, QList<const Record *>> byRound;
    for (const Record &r : records)
        if (!r.round.isEmpty() && !r.player.isEmpty() && !r.round.contains(QLatin1Char(':')))
            byRound[r.round] << &r;
    QMap<QString, Tournament> out;
    for (auto it = byRound.cbegin(); it != byRound.cend(); ++it) {
        const QList<const Record *> &list = it.value();
        Tournament t;
        const Record *created = nullptr;
        for (const Record *r : list) {
            int size = 0, days = 0;
            QString name;
            if (r->kind == QLatin1String(Kind::Tournament) && createdBy(it.key(), r->author)
                && decodeTournament(r->payload, &size, &days, &name) && (!created || r->id < created->id)) {
                created = r;
                t.size = size;
                t.moveDays = days;
                t.name = name;
            }
        }
        if (!created)
            continue;
        t.id = it.key();
        t.organizer = created->player;
        t.created = created->ts;
        auto author = [&t](const Record *r) { t.authorOf.insert(r->player, r->author); };
        author(created);

        // Lancement : la liste de l'organisateur (le plus petit identifiant), faite de joueurs qui se sont inscrits
        // (une désinscription ultérieure n'y change rien : la liste est figée) ; sans cela, l'organisateur pourrait
        // y mettre n'importe quoi, et faire créer des dizaines de parties fantômes
        QSet<QString> joinedOnce{t.organizer};
        for (const Record *r : list)
            if (r->kind == QLatin1String(Kind::Join))
                joinedOnce.insert(r->player);
        const Record *start = nullptr;
        QStringList players;
        bool cancelled = false;
        for (const Record *r : list) {
            if (r->player != t.organizer)
                continue;
            if (r->kind == QLatin1String(Kind::Cancel))
                cancelled = true;
            if (r->kind != QLatin1String(Kind::Start) || (start && r->id > start->id))
                continue;
            const QStringList names = r->payload.split(QLatin1Char(','));
            const QSet<QString> unique(names.cbegin(), names.cend());
            if (names.size() < MinPlayers || names.size() > MaxPlayers || unique.size() != names.size()
                || !joinedOnce.contains(unique))
                continue;
            start = r;
            players = names;
        }

        // Inscriptions : la dernière décision de chacun ; l'organisateur d'abord
        QHash<QString, const Record *> latest;
        for (const Record *r : list)
            if ((r->kind == QLatin1String(Kind::Join) || r->kind == QLatin1String(Kind::Leave))
                && (!latest.contains(r->player) || before(latest.value(r->player), r))) {
                latest.insert(r->player, r);
                author(r);
            }
        QList<const Record *> joined;
        for (const Record *r : latest)
            if (r->kind == QLatin1String(Kind::Join) && r->player != t.organizer)
                joined << r;
        std::sort(joined.begin(), joined.end(), before);
        t.entrants << t.organizer;
        for (const Record *r : joined)
            t.entrants << r->player;

        if (start) { // l'emporte sur une annulation croisée
            t.status = Tournament::Status::Running;
            t.started = start->ts;
            t.players = players;
            for (int i = 0; i < players.size(); ++i)
                for (int j = i + 1; j < players.size(); ++j)
                    t.matchIds << tournamentMatchId(t.id, i, j);
        } else if (cancelled) {
            t.status = Tournament::Status::Cancelled;
        }
        out.insert(t.id, t);
    }
    return out;
}

} // namespace

QHash<QString, Setup> tournamentSetups(const QList<Record> &records)
{
    QHash<QString, Setup> out;
    for (const Tournament &t : parse(records)) {
        for (int i = 0; i < t.players.size(); ++i)
            for (int j = i + 1; j < t.players.size(); ++j) {
                Setup s;
                const bool firstIsBlack = (i + j) % 2 == 0;
                s.black = firstIsBlack ? t.players[i] : t.players[j];
                s.white = firstIsBlack ? t.players[j] : t.players[i];
                s.size = t.size;
                s.moveDays = t.moveDays;
                s.startedAt = t.started;
                s.tournamentId = t.id;
                out.insert(tournamentMatchId(t.id, i, j), s);
            }
    }
    return out;
}

QList<Tournament> tournaments(const QList<Record> &records, const QList<Match> &matches)
{
    QHash<QString, const Match *> byId;
    for (const Match &m : matches)
        byId.insert(m.id, &m);
    QList<Tournament> out;
    for (Tournament t : parse(records)) {
        if (t.status == Tournament::Status::Running) {
            QHash<QString, Tournament::Standing> standings;
            for (const QString &p : t.players)
                standings[p].player = p;
            bool done = true;
            for (const QString &id : t.matchIds) {
                const Match *m = byId.value(id);
                if (!m || m->status != Match::Status::Finished) {
                    done = false;
                    continue;
                }
                t.finished = qMax(t.finished, m->updated);
                for (auto it = m->authorOf.cbegin(); it != m->authorOf.cend(); ++it)
                    t.authorOf.insert(it.key(), it.value());
                const QString winner = m->playerOf(m->winner()), loser = m->playerOf(opponent(m->winner()));
                if (winner.isEmpty() || loser.isEmpty())
                    continue; // ne devrait pas arriver : une partie finie a un vainqueur
                ++standings[winner].points;
                ++standings[winner].played;
                ++standings[loser].played;
                ++standings[loser].losses;
            }
            t.standings = standings.values();
            std::sort(t.standings.begin(), t.standings.end(),
                      [](const Tournament::Standing &a, const Tournament::Standing &b) {
                          if (a.points != b.points)
                              return a.points > b.points;
                          if (a.losses != b.losses)
                              return a.losses < b.losses;
                          return a.player < b.player;
                      });
            if (done) {
                t.status = Tournament::Status::Finished;
                for (const Tournament::Standing &s : t.standings)
                    if (s.points == t.standings.first().points)
                        t.winners << s.player;
            } else {
                t.finished = 0;
            }
        }
        out << t;
    }
    std::stable_sort(out.begin(), out.end(), [](const Tournament &a, const Tournament &b) { return a.created > b.created; });
    return out;
}

QList<Tournament> tournaments(const QList<Record> &records)
{
    return tournaments(records, matches(records));
}

Tournament tournament(const QList<Record> &records, const QString &id)
{
    for (const Tournament &t : tournaments(records))
        if (t.id == id)
            return t;
    return {};
}

} // namespace Go
