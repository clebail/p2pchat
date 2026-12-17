#include "folderpull.h"

#include <algorithm>

namespace FolderSync {

bool winsConflict(const FileEntry &a, const FileEntry &b)
{
    if (a.deleted != b.deleted)
        return !a.deleted;
    if (a.modifiedMs != b.modifiedMs)
        return a.modifiedMs > b.modifiedMs;
    return a.blocksHash > b.blocksHash;
}

QList<Action> plan(const Index &local, const std::map<QString, const Index *> &remotes,
                   const QSet<QString> &connected)
{
    // Chemins connus des autres postes, et pour chacun la version globale parmi les leurs
    struct Global
    {
        FileEntry entry;
        QString device;
    };
    std::map<QString, Global> globals;
    for (const auto &[device, index] : remotes) {
        if (!index)
            continue;
        const QList<FileEntry> entries = index->entries();
        for (const FileEntry &e : entries) {
            auto it = globals.find(e.path);
            if (it == globals.end()) {
                globals.emplace(e.path, Global{e, device});
                continue;
            }
            const Version::Order order = e.version.compare(it->second.entry.version);
            if (order == Version::Newer || (order == Version::Concurrent && winsConflict(e, it->second.entry)))
                it->second = Global{e, device};
        }
    }

    QList<Action> out;
    for (const auto &[path, global] : globals) {
        const FileEntry &g = global.entry;
        const FileEntry *mine = local.entry(path);
        const Version::Order order = mine ? g.version.compare(mine->version) : Version::Newer;
        if (order == Version::Equal || order == Version::Older)
            continue;
        if (order == Version::Concurrent && !mine->sameContent(g) && !winsConflict(g, *mine))
            continue; // la nôtre gagne
        Action a;
        a.target = g;
        a.target.blocks.clear();
        if (mine) {
            a.base = *mine;
            a.target.version = g.version.merged(mine->version);
        }
        if (mine && mine->sameContent(g)) {
            a.kind = Action::Adopt;
            a.target.modifiedMs = mine->modifiedMs; // le fichier ne change pas
            a.target.blocks = mine->blocks;
        } else if (g.deleted) {
            if (!mine || mine->deleted)
                continue; // jamais eu ici
            a.kind = Action::Delete;
        } else {
            a.kind = Action::Fetch;
            a.conflict = order == Version::Concurrent && mine && !mine->deleted;
            // Le poste de la version globale d'abord, puis les autres qui ont le même contenu
            if (connected.contains(global.device))
                a.sources << global.device;
            for (const auto &[device, index] : remotes) {
                const FileEntry *e = index ? index->entry(path) : nullptr;
                if (device != global.device && connected.contains(device) && e && !e->deleted &&
                    e->blocksHash == g.blocksHash && e->size == g.size)
                    a.sources << device;
            }
        }
        out << a;
    }
    return out;
}

} // namespace FolderSync
