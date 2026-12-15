#include "appinstall.h"

#include "chatstyle.h"
#include "filestore.h"
#include "library.h"
#include "plainbox.h"

#include <QDialogButtonBox>
#include <QHBoxLayout>
#include <QLabel>
#include <QLocale>
#include <QListWidget>
#include <QMessageBox>
#include <QPushButton>
#include <QVBoxLayout>

namespace {

QString kindText(const QString &kind)
{
    if (kind == QLatin1String("daily"))
        return AppInstallDialog::tr("une fois par jour");
    if (kind == QLatin1String("match"))
        return AppInstallDialog::tr("entre membres");
    if (kind == QLatin1String("free"))
        return AppInstallDialog::tr("quand on veut");
    return kind;
}

} // namespace

QString AppInstallDialog::groupedFingerprint(const QString &fingerprint)
{
    QStringList groups;
    for (int i = 0; i < fingerprint.size(); i += 4)
        groups << fingerprint.mid(i, 4);
    return groups.join(QLatin1Char(' '));
}

QString AppInstallDialog::describe(const Apps::Package &p, const QString &author,
                                    const std::optional<Apps::Package> &replaced, const QStringList &otherAuthors)
{
    QStringList lines;
    lines << tr("%1 %2, version %3 (%4)").arg(p.icon, p.name, QString::number(p.version), kindText(p.kind));
    if (!p.description.isEmpty())
        lines << p.description;
    lines << QString();
    lines << (author.isEmpty() ? tr("Auteur : inconnu. Il ne fait pas partie de cette conversation : installez cette "
                                    "application seulement si vous savez d'où elle vient.")
                               : tr("Auteur : %1 (signature vérifiée)").arg(author));
    if (!otherAuthors.isEmpty())
        lines << tr("Attention : exactement la même application a aussi été partagée sous la signature de %1. "
                    "L'un des deux a signé le travail de l'autre : installez la version de son véritable auteur, "
                    "ses mises à jour viendront de lui.")
                     .arg(QLocale().createSeparatedList(otherAuthors));
    lines << tr("Empreinte : %1").arg(groupedFingerprint(p.fingerprint));
    lines << tr("Taille : %1").arg(Files::formatSize(p.size));
    if (replaced) {
        if (replaced->fingerprint == p.fingerprint)
            lines << tr("Cette application est déjà installée, identique.");
        else
            lines << tr("Remplace la version %1 installée (empreinte %2…) : ce qui a été commencé avec elle "
                        "ne pourra plus servir sur ce poste.")
                         .arg(replaced->version)
                         .arg(groupedFingerprint(replaced->fingerprint.left(8)));
        if (replaced->author != p.author)
            lines << tr("Attention : la version installée n'a pas le même auteur.");
    }
    lines << QString();
    lines << tr("Une application tourne dans un bac à sable : elle n'a accès ni au réseau, ni à vos fichiers, ni à vos "
                "clés, et ne publie rien dans une conversation sans une action de votre part dans sa fenêtre. Elle est "
                "installée pour toutes vos conversations, et se désinstalle depuis 🧩 → Applications installées.");
    return lines.join(QLatin1Char('\n'));
}

AppInstallDialog::AppInstallDialog(const Apps::Package &package, const QString &author,
                                     const std::optional<Apps::Package> &replaced, const QStringList &otherAuthors,
                                     QWidget *parent)
    : QDialog(parent)
{
    setWindowTitle(tr("Installer une application"));
    if (!package.icon.isEmpty())
        setWindowIcon(ChatStyle::emojiIcon(package.icon));
    auto *layout = new QVBoxLayout(this);
    auto *text = new QLabel(describe(package, author, replaced, otherAuthors), this);
    text->setTextFormat(Qt::PlainText); // tout vient du paquet ou des pseudos : jamais lu comme du HTML
    text->setWordWrap(true);
    text->setTextInteractionFlags(Qt::TextSelectableByMouse);
    text->setMinimumWidth(460);
    layout->addWidget(text);
    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Cancel, this);
    QPushButton *install = buttons->addButton(replaced ? tr("Remplacer") : tr("Installer"),
                                              QDialogButtonBox::AcceptRole);
    install->setObjectName(QStringLiteral("install"));
    install->setEnabled(!replaced || replaced->fingerprint != package.fingerprint);
    buttons->button(QDialogButtonBox::Cancel)->setDefault(author.isEmpty()); // auteur inconnu : Entrée n'installe pas
    connect(buttons, &QDialogButtonBox::accepted, this, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
    layout->addWidget(buttons);
}

InstalledAppsDialog::InstalledAppsDialog(Apps::Library &library, std::function<void()> installFromFile,
                                           std::function<void(const QString &)> share, QWidget *parent)
    : QDialog(parent), m_library(library)
{
    setWindowTitle(tr("Applications installées"));
    auto *layout = new QVBoxLayout(this);
    auto *intro = new QLabel(tr("Les applications reçues dans une conversation (fichiers .p2papp), pour toutes vos "
                                "conversations. Celles intégrées à P2P Chat n'apparaissent pas ici."),
                             this);
    intro->setWordWrap(true);
    layout->addWidget(intro);
    m_list = new QListWidget(this);
    m_list->setWordWrap(true);
    m_list->setIconSize(QSize(28, 28));
    layout->addWidget(m_list, 1);
    auto *row = new QHBoxLayout;
    auto *add = new QPushButton(tr("Installer depuis un fichier…"), this);
    m_share = new QPushButton(tr("Partager dans la conversation"), this);
    m_uninstall = new QPushButton(tr("Désinstaller"), this);
    for (QPushButton *b : {add, m_share, m_uninstall}) {
        b->setAutoDefault(false);
        row->addWidget(b);
    }
    row->addStretch(1);
    layout->addLayout(row);
    auto *close = new QDialogButtonBox(QDialogButtonBox::Close, this);
    connect(close, &QDialogButtonBox::rejected, this, &QDialog::reject);
    layout->addWidget(close);

    auto selected = [this] { return m_list->currentItem() ? m_list->currentItem()->data(Qt::UserRole).toString() : QString(); };
    connect(add, &QPushButton::clicked, this, [installFromFile] { installFromFile(); });
    connect(m_share, &QPushButton::clicked, this, [this, share, selected] {
        if (!selected().isEmpty()) {
            share(selected());
            accept(); // la pièce jointe attend dans la zone de saisie
        }
    });
    connect(m_uninstall, &QPushButton::clicked, this, [this, selected] {
        const std::optional<Apps::Package> p = m_library.find(selected());
        if (p && PlainBox::question(this, windowTitle(),
                                    tr("Désinstaller %1 ? Ce qui a été fait avec elle ne pourra plus s'afficher sur ce poste.")
                                        .arg(p->name))
                     == QMessageBox::Yes)
            m_library.uninstall(p->id);
    });
    connect(m_list, &QListWidget::currentRowChanged, this, [this] {
        m_share->setEnabled(m_list->currentItem());
        m_uninstall->setEnabled(m_list->currentItem());
    });
    connect(&library, &Apps::Library::changed, this, &InstalledAppsDialog::refresh);
    refresh();
    resize(560, 380);
}

void InstalledAppsDialog::refresh()
{
    m_list->clear();
    for (const Apps::Package &p : m_library.installed()) {
        auto *item = new QListWidgetItem(tr("%1, version %2 · %3\n%4")
                                             .arg(p.name, QString::number(p.version), Files::formatSize(p.size),
                                                  p.description),
                                         m_list);
        if (!p.icon.isEmpty())
            item->setIcon(ChatStyle::emojiIcon(p.icon));
        item->setData(Qt::UserRole, p.id);
    }
    if (m_list->count() == 0) {
        auto *none = new QListWidgetItem(tr("Aucune application installée pour l'instant."), m_list);
        none->setFlags(Qt::NoItemFlags);
    }
    m_share->setEnabled(false);
    m_uninstall->setEnabled(false);
}
