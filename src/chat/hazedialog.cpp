#include "hazedialog.h"

#include "hazerules.h"
#include "hazeview.h"

#include <QDateTime>
#include <QHBoxLayout>
#include <QLocale>
#include <QPushButton>

HazeDialog::HazeDialog(Conversation &conversation, QWidget *parent)
    : DailyDialog(conversation, QString::fromLatin1(Haze::GameName),
                  tr("Haze du %1")
                      .arg(QLocale().toString(Daily::todayUtc(QDateTime::currentMSecsSinceEpoch()),
                                              QLocale::LongFormat)),
                  tr("Tracez un seul chemin qui passe par toutes les cases, de case voisine en case voisine, en "
                     "touchant les numéros dans l'ordre : du 1 jusqu'au dernier. Les traits épais sont des murs."),
                  parent)
{
    m_view = new HazeView(this);
    setPlayArea(m_view);
    m_restart = new QPushButton(tr("Recommencer"), this);
    m_restart->setAutoDefault(false);
    m_restart->setEnabled(false);
    connect(m_restart, &QPushButton::clicked, m_view, &HazeView::clearPath);
    actionRow()->addWidget(m_restart);
    connect(m_view, &HazeView::solved, this, [this] {
        m_restart->setEnabled(false);
        m_view->setReadOnly(true);
        const QVector<int> path = m_view->path();
        finish([path](qint64 ms) { return Haze::encodeResult(path, ms); });
    });
    resize(420, 640);
    refresh();
}

void HazeDialog::start()
{
    m_view->setPuzzle(Haze::rulesOf(*board()).puzzle(day()));
    m_restart->setEnabled(true);
}

void HazeDialog::showPlayed(const QString &payload)
{
    m_view->setPuzzle(Haze::rulesOf(*board()).puzzle(day()));
    QVector<int> path;
    qint64 ms = 0;
    if (Haze::decodeResult(payload, &path, &ms))
        m_view->setPath(path);
    m_view->setReadOnly(true);
}
