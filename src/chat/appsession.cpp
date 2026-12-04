#include "appsession.h"

#include "appview.h"
#include "package.h"
#include "script.h"

#include <QCoreApplication>
#include <QPushButton>

AppSession::AppSession(ShowError showError)
    : m_showError(std::move(showError)), m_script(std::make_unique<Apps::Script>())
{
}

AppSession::~AppSession() = default;

bool AppSession::load(const Apps::Package *package)
{
    m_loaded = package && m_script->load(package->source);
    if (!m_loaded) {
        m_error = package ? m_script->error()
                          : QCoreApplication::translate("AppSession", "paquet introuvable");
        m_showError(QCoreApplication::translate("AppSession", "L'app ne peut pas démarrer : %1").arg(m_error));
        return false;
    }
    m_assets = package->assets;
    return true;
}

void AppSession::setContext(const QJsonObject &context)
{
    m_script->setContext(context, m_assets);
}

bool AppSession::has(const QString &function) const
{
    return m_loaded && m_script->has(function);
}

bool AppSession::call(const QString &function, const QJsonArray &args, QJsonValue *result)
{
    if (!m_loaded)
        return false;
    if (m_contextSource)
        setContext(m_contextSource());
    const std::optional<QJsonValue> r = m_script->call(function, args);
    if (!r) {
        m_error = m_script->error();
        m_showError(QCoreApplication::translate("AppSession", "L'app ne répond pas : %1").arg(m_error));
        return false;
    }
    *result = *r;
    return true;
}

void AppSession::connectView(AppView *view, QObject *receiver,
                             const std::function<void(const QJsonObject &)> &input)
{
    QObject::connect(view, &AppView::itemClicked, receiver, [input](const QString &id) { input({{"click", id}}); });
    QObject::connect(view, &AppView::itemDragged, receiver, [input](const QString &id) { input({{"drag", id}}); });
    QObject::connect(view, &AppView::itemFlagged, receiver, [input](const QString &id) { input({{"flag", id}}); });
    QObject::connect(view, &AppView::keyPressed, receiver,
                     [input](const QString &key, const QString &text) { input({{"key", key}, {"text", text}}); });
}

ButtonRow::ButtonRow(QWidget *owner, int maxButtons, std::function<void(const QString &id)> clicked)
    : m_owner(owner), m_max(maxButtons), m_clicked(std::move(clicked))
{
}

void ButtonRow::setButtons(const QJsonArray &buttons)
{
    QList<QJsonObject> wanted;
    QStringList ids;
    for (const QJsonValue &v : buttons) {
        const QJsonObject b = v.toObject();
        const QString id = b.value(QStringLiteral("id")).toVariant().toString().left(MaxId);
        if (!id.isEmpty() && wanted.size() < m_max && !ids.contains(id)) {
            wanted << b;
            ids << id;
        }
    }
    if (ids != m_ids) {
        m_ids = ids;
        while (QLayoutItem *item = takeAt(0)) {
            if (QWidget *w = item->widget()) {
                w->hide();
                w->deleteLater(); // peut-être celui qu'on vient de cliquer
            }
            delete item;
        }
        for (const QString &id : ids) {
            auto *button = new QPushButton(m_owner);
            button->setObjectName(QStringLiteral("button:") + id);
            button->setAutoDefault(false);
            button->setFocusPolicy(Qt::NoFocus); // le clavier reste au jeu
            QObject::connect(button, &QPushButton::clicked, m_owner, [this, id] { m_clicked(id); });
            addWidget(button);
            if (m_owner->isVisible())
                button->show();
        }
    }
    for (int i = 0; i < wanted.size(); ++i) {
        auto *button = static_cast<QPushButton *>(itemAt(i)->widget());
        const QString label = wanted[i].value(QStringLiteral("label")).toVariant().toString().left(MaxLabel);
        button->setText(QString(label).replace(QLatin1Char('&'), QStringLiteral("&&"))); // pas de raccourci
        button->setEnabled(wanted[i].value(QStringLiteral("enabled")).toBool(true));
    }
}
