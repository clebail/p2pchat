#include "scriptdailydialog.h"

#include "chatstyle.h"
#include "conversation.h"
#include "appview.h"
#include "package.h"
#include "script.h"
#include "scriptrules.h"
#include "spellchecker.h"

#include <QDateTime>
#include <QHBoxLayout>
#include <QLabel>
#include <QLocale>
#include <QPushButton>
#include <QTimer>

namespace {

// Un mot sans accents, en capitales (« œuf » -> « OEUF ») : ce que compare known()
QString folded(const QString &word)
{
    QString out;
    for (const QChar c : word.trimmed().normalized(QString::NormalizationForm_D)) {
        if (c.category() == QChar::Mark_NonSpacing)
            continue; // accent détaché par la décomposition
        const QChar u = c.toUpper();
        if (u == QChar(0x152)) // Œ
            out += QLatin1String("OE");
        else if (u == QChar(0xC6)) // Æ
            out += QLatin1String("AE");
        else
            out += u;
    }
    return out;
}

} // namespace

ScriptDailyDialog::ScriptDailyDialog(Conversation &conversation, const QString &game, QWidget *parent)
    : DailyDialog(conversation, game, parent), m_game(game), m_script(std::make_unique<Apps::Script>())
{
    m_view = new AppView(this);
    setPlayArea(m_view);
    m_buttons = new QHBoxLayout;
    actionRow()->addLayout(m_buttons);
    m_hint = new QLabel(this);
    m_hint->setTextFormat(Qt::PlainText);
    actionRow()->addWidget(m_hint);
    connect(m_view, &AppView::itemClicked, this, [this](const QString &id) { input({{"click", id}}); });
    connect(m_view, &AppView::itemDragged, this, [this](const QString &id) { input({{"drag", id}}); });
    connect(m_view, &AppView::keyPressed, this,
            [this](const QString &key, const QString &text) { input({{"key", key}, {"text", text}}); });

    const Apps::Package *package = conversation.dailyPackage(game);
    const QDate today = Daily::todayUtc(QDateTime::currentMSecsSinceEpoch());
    setWindowTitle(tr("%1 du %2").arg(package ? package->name : game, QLocale().toString(today, QLocale::LongFormat)));
    resize(420, 700);
    m_loaded = package && m_script->load(package->source);
    if (!m_loaded) {
        showHint(tr("L'app ne peut pas démarrer : %1").arg(package ? m_script->error() : tr("paquet introuvable")),
                 true);
        return;
    }
    if (!package->icon.isEmpty())
        setWindowIcon(ChatStyle::emojiIcon(package->icon));
    m_script->setContext({{"seed", conversation.node().groupId()},
                          {"lang", QLocale().language() == QLocale::French ? "fr" : "en"}},
                         package->assets);
    m_view->setAssets(package->assets);
    // Dictionnaire demandé par le paquet, s'il est installé : chargé une fois pour cette fenêtre
    if (!package->dictionary.isEmpty() && SpellChecker::supported()) {
        const QString dic = SpellChecker::findDictionary(package->dictionary);
        if (!dic.isEmpty()) {
            m_spell = std::make_unique<SpellChecker>();
            if (!m_spell->load(dic))
                m_spell.reset();
        }
    }
    const SpellChecker *spell = m_spell.get();
    m_script->setWordCheck([spell](const QString &word) { return known(spell, word); });
    QJsonValue rules;
    if (m_script->has(QStringLiteral("rules")) && call(QStringLiteral("rules"), {}, &rules))
        setRules(rules.toString().left(2000));
    refresh();
}

ScriptDailyDialog::~ScriptDailyDialog() = default;

bool ScriptDailyDialog::known(const SpellChecker *spell, const QString &word)
{
    if (!spell || !spell->isLoaded())
        return true;
    const QString lower = word.toLower();
    if (spell->isCorrect(lower))
        return true;
    // Le dictionnaire veut les accents (« école ») : une suggestion qui redonne le même mot sans eux suffit
    const QString target = folded(word);
    for (const QString &s : spell->suggestions(lower, 10))
        if (folded(s) == target)
            return true;
    return false;
}

QString ScriptDailyDialog::hint() const
{
    return m_hint->text();
}

QJsonValue ScriptDailyDialog::dayData() const
{
    Daily::Board *b = board();
    auto *rules = b ? dynamic_cast<Apps::ScriptRules *>(&b->rules()) : nullptr;
    return rules ? rules->dayData(day()) : QJsonValue();
}

bool ScriptDailyDialog::call(const QString &function, const QJsonArray &args, QJsonValue *result) const
{
    if (!m_loaded)
        return false;
    const std::optional<QJsonValue> r = m_script->call(function, args);
    if (!r) {
        const_cast<ScriptDailyDialog *>(this)->showHint(tr("L'app ne répond pas : %1").arg(m_script->error()), true);
        return false;
    }
    *result = *r;
    return true;
}

QString ScriptDailyDialog::scoreText(const Daily::Score &score) const
{
    QJsonValue text;
    if (m_loaded && m_script->has(QStringLiteral("score"))
        && call(QStringLiteral("score"),
                {QJsonObject{{"solved", score.solved},
                             {"rank", score.rank},
                             {"ms", double(score.ms)},
                             {"time", Conversation::formatDuration(score.ms)}}},
                &text)
        && text.isString())
        return text.toString().left(100);
    return DailyDialog::scoreText(score);
}

void ScriptDailyDialog::render()
{
    QJsonValue scene;
    if (call(QStringLiteral("render"), {dayData(), m_state}, &scene))
        m_view->setScene(scene.toObject());
    renderButtons();
}

void ScriptDailyDialog::renderButtons()
{
    QJsonValue buttons;
    if (!m_loaded || !m_script->has(QStringLiteral("buttons"))
        || !call(QStringLiteral("buttons"), {dayData(), m_state}, &buttons))
        buttons = QJsonArray();
    if (buttons.toArray() == m_buttonsShown)
        return;
    m_buttonsShown = buttons.toArray();
    // Au plus 4, identifiant non vide
    QList<QJsonObject> wanted;
    QStringList ids;
    for (const QJsonValue &v : m_buttonsShown) {
        const QJsonObject b = v.toObject();
        const QString id = b.value(QStringLiteral("id")).toString();
        if (!id.isEmpty() && wanted.size() < 4 && !ids.contains(id)) {
            wanted << b;
            ids << id;
        }
    }
    QStringList shown;
    for (int i = 0; i < m_buttons->count(); ++i)
        shown << m_buttons->itemAt(i)->widget()->objectName().mid(7);
    // Mêmes boutons : mis à jour sur place (celui qu'on vient de cliquer est peut-être encore dans son signal)
    if (shown != ids) {
        while (QLayoutItem *item = m_buttons->takeAt(0)) {
            item->widget()->hide();
            item->widget()->deleteLater();
            delete item;
        }
        for (const QString &id : ids) {
            auto *button = new QPushButton(this);
            button->setObjectName(QStringLiteral("button:") + id);
            button->setAutoDefault(false);
            button->setFocusPolicy(Qt::NoFocus); // le clavier reste au jeu
            connect(button, &QPushButton::clicked, this, [this, id] { input({{"action", id}}); });
            m_buttons->addWidget(button);
        }
    }
    for (int i = 0; i < wanted.size(); ++i) {
        auto *button = static_cast<QPushButton *>(m_buttons->itemAt(i)->widget());
        button->setText(wanted[i].value(QStringLiteral("label")).toString().left(40).replace('&', QStringLiteral("&&")));
        button->setEnabled(wanted[i].value(QStringLiteral("enabled")).toBool(true));
    }
}

void ScriptDailyDialog::ended()
{
    QJsonValue text;
    if (m_loaded && m_script->has(QStringLiteral("ended"))
        && call(QStringLiteral("ended"), {dayData(), m_state}, &text) && text.isString())
        showHint(text.toString().left(200), true);
}

void ScriptDailyDialog::start()
{
    QJsonValue view;
    const QString saved = conversation()->dailyProgress(m_game, day());
    if (call(QStringLiteral("start"), {dayData(), saved}, &view))
        m_state = view.toObject();
    render();
}

void ScriptDailyDialog::showPlayed(const QString &payload)
{
    QJsonValue view;
    if (call(QStringLiteral("played"), {dayData(), payload}, &view))
        m_state = view.toObject();
    render();
    ended();
}

void ScriptDailyDialog::input(const QJsonObject &event)
{
    QJsonValue answer;
    if (m_state.isEmpty() || !call(QStringLiteral("input"), {dayData(), m_state, event}, &answer))
        return;
    const QJsonObject r = answer.toObject();
    if (r.value(QStringLiteral("view")).isObject())
        m_state = r.value(QStringLiteral("view")).toObject();
    render();
    const QString hint = r.value(QStringLiteral("hint")).toString();
    if (!hint.isEmpty()) {
        showHint(hint.left(200));
        return;
    }
    Conversation *c = conversation();
    const bool done = r.value(QStringLiteral("done")).toBool();
    // Partie en cours : gardée si on ferme la fenêtre ; finie, elle ne s'efface qu'une fois le résultat publié
    if (r.contains(QStringLiteral("save")) && c && !done) {
        m_hint->clear();
        c->setDailyProgress(m_game, day(), r.value(QStringLiteral("save")).toString().left(1000));
    }
    if (done) {
        const QJsonValue data = dayData(), state = m_state;
        const bool published = finish([this, data, state](qint64 ms) -> std::optional<QString> {
            QJsonValue payload;
            if (!call(QStringLiteral("result"), {data, state, double(ms)}, &payload))
                return std::nullopt; // l'erreur est affichée (cf. call)
            return payload.isString() ? std::optional<QString>(payload.toString()) : std::nullopt;
        });
        if (published)
            ended();
    }
}

void ScriptDailyDialog::showHint(const QString &hint, bool lasting)
{
    m_hint->setText(hint);
    if (!lasting)
        QTimer::singleShot(2500, m_hint, [this, hint] {
            if (m_hint->text() == hint)
                m_hint->clear();
        });
}
