#include "appview.h"
#include "chatstyle.h"
#include "theme.h"
#include "touchmode.h"

#include <QBuffer>
#include <QHash>
#include <QImageReader>
#include <QJsonArray>
#include <QKeyEvent>
#include <QMouseEvent>
#include <QNativeGestureEvent>
#include <QPainter>
#include <QPainterPath>
#include <QTouchEvent>
#include <QWheelEvent>

#include <cmath>
#include <utility>

namespace {

// Un doigt d'un toucher (Qt 5 : QTouchEvent::TouchPoint ; Qt 6 : QEventPoint)
struct Finger
{
    enum State { Pressed, Moved, Released, Still } state;
    QPointF pos;
};

QList<Finger> fingers(const QTouchEvent *e)
{
    QList<Finger> out;
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
    for (const QEventPoint &p : e->points()) {
        const QEventPoint::State s = p.state();
        out.append({s == QEventPoint::Pressed    ? Finger::Pressed
                    : s == QEventPoint::Updated  ? Finger::Moved
                    : s == QEventPoint::Released ? Finger::Released
                                                 : Finger::Still,
                    p.position()});
    }
#else
    for (const QTouchEvent::TouchPoint &p : e->touchPoints()) {
        const Qt::TouchPointState s = p.state();
        out.append({s == Qt::TouchPointPressed    ? Finger::Pressed
                    : s == Qt::TouchPointMoved    ? Finger::Moved
                    : s == Qt::TouchPointReleased ? Finger::Released
                                                  : Finger::Still,
                    p.pos()});
    }
#endif
    return out;
}

QPointF positionOf(const QMouseEvent *e)
{
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
    return e->position();
#else
    return e->localPos();
#endif
}

QList<qreal> numbers(const QJsonValue &v, int count)
{
    QList<qreal> out;
    const QJsonArray a = v.toArray();
    if (a.size() != count)
        return {};
    for (const QJsonValue &n : a) {
        if (!n.isDouble() || !qIsFinite(n.toDouble()))
            return {};
        out << n.toDouble();
    }
    return out;
}

} // namespace

AppView::AppView(QWidget *parent) : QWidget(parent)
{
    setFocusPolicy(Qt::StrongFocus);
    setMouseTracking(true); // survol (hoverOnly)
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
    // Passage au mode sombre ou clair : la scène relue, ses couleurs nommées avec (cf. color)
    connect(Theme::Notifier::instance(), &Theme::Notifier::changed, this, [this] { setScene(m_scene); });
    if (TouchMode::enabled())
        setAttribute(Qt::WA_AcceptTouchEvents); // deux doigts : zoom (cf. touch)
    m_longPress.setSingleShot(true);
    m_longPress.setInterval(LongPressMs);
    connect(&m_longPress, &QTimer::timeout, this, [this] { // appui long : clic droit (le drapeau du démineur)
        if (m_pending.isEmpty())
            return;
        m_flagged = true;
        emit itemFlagged(std::exchange(m_pending, QString()));
    });
}

QColor AppView::color(const QString &name)
{
    // Couleurs Material 3, comme la conversation et les autres jeux. En mode sombre, celles qui se posent sur le fond
    // de la fenêtre s'inversent (encre claire, touches et cases vides sombres) ; les autres ne changent pas.
    static const QHash<QString, QColor> palette{
        {QStringLiteral("correct"), QColor("#146c2e")}, {QStringLiteral("present"), QColor("#c28a00")},
        {QStringLiteral("absent"), QColor("#5f6368")},  {QStringLiteral("key"), QColor("#e9eef6")},
        {QStringLiteral("empty"), QColor("#dde3ea")},   {QStringLiteral("typed"), QColor("#5f6368")},
        {QStringLiteral("ink"), QColor("#1f1f1f")},     {QStringLiteral("accent"), QColor("#0b57d0")},
        {QStringLiteral("danger"), QColor("#b3261e")},  {QStringLiteral("wood"), QColor("#dcb35c")},
        {QStringLiteral("white"), QColor(Qt::white)},   {QStringLiteral("black"), QColor(Qt::black)},
    };
    static const QHash<QString, QColor> night{
        {QStringLiteral("key"), QColor("#3c4043")},   {QStringLiteral("empty"), QColor("#3c4043")},
        {QStringLiteral("typed"), QColor("#9aa0a6")}, {QStringLiteral("ink"), QColor("#e3e3e3")},
        {QStringLiteral("accent"), QColor("#a8c7fa")},
    };
    if (name.startsWith(QLatin1Char('#')) && (name.size() == 7 || name.size() == 9))
        return QColor(name); // #rrggbb, #aarrggbb
    if (Theme::dark() && night.contains(name))
        return night.value(name);
    return palette.value(name);
}

void AppView::setAssets(const QHash<QString, QByteArray> &assets)
{
    m_assets = assets;
    m_images.clear();
    update();
}

QImage AppView::image(const QString &name) const
{
    const auto cached = m_images.constFind(name);
    if (cached != m_images.constEnd())
        return *cached;
    QImage out;
    const QByteArray bytes = m_assets.value(name);
    if (!bytes.isEmpty() && bytes.size() <= MaxImageBytes) {
        QBuffer buffer;
        buffer.setData(bytes);
        QImageReader reader(&buffer, "png");
        reader.setAutoDetectImageFormat(false); // aucun autre décodeur (cf. Attachment::decode)
        reader.setDecideFormatFromContent(false);
        const QSize size = reader.size(); // lue dans l'en-tête, avant de décoder
        if (size.isValid() && size.width() <= MaxImageSide && size.height() <= MaxImageSide)
            out = reader.read();
    }
    m_images.insert(name, out);
    return out;
}

void AppView::setScene(const QJsonObject &scene)
{
    m_scene = scene;
    m_items.clear();
    const QList<qreal> size = numbers(scene.value(QStringLiteral("size")), 2);
    const QJsonArray items = scene.value(QStringLiteral("items")).toArray();
    m_swipeScene = scene.value(QStringLiteral("swipe")).toBool();
    const QSizeF before = m_size;
    m_size = size.isEmpty() || size[0] <= 0 || size[1] <= 0 ? QSizeF() : QSizeF(size[0], size[1]);
    if (m_size != before) { // autre niveau : vue d'ensemble
        m_zoom = 1;
        m_pan = {};
    }
    if (m_size.isEmpty() || items.size() > MaxItems) {
        update();
        return;
    }
    for (const QJsonValue &v : items) {
        const QJsonObject o = v.toObject();
        Item it;
        it.fill = color(o.value(QStringLiteral("fill")).toString());
        it.stroke = color(o.value(QStringLiteral("stroke")).toString());
        it.width = qBound(0.0, o.value(QStringLiteral("width")).toDouble(1), 100.0);
        it.radius = qBound(0.0, o.value(QStringLiteral("radius")).toDouble(), 1e6);
        it.bold = o.value(QStringLiteral("bold")).toBool();
        it.id = o.value(QStringLiteral("id")).toString().left(64);
        it.round = o.value(QStringLiteral("round")).toBool();
        it.opacity = qBound(0.0, o.value(QStringLiteral("opacity")).toDouble(1), 1.0);
        it.dash = o.value(QStringLiteral("dash")).toBool();
        it.hoverOnly = o.value(QStringLiteral("hoverOnly")).toBool() && !it.id.isEmpty();
        const QJsonArray gradient = o.value(QStringLiteral("gradient")).toArray();
        if (gradient.size() == 2) {
            it.fill = color(gradient[0].toString());
            it.gradientEdge = color(gradient[1].toString());
        }
        if (o.contains(QStringLiteral("image"))) {
            const QList<qreal> r = numbers(o.value(QStringLiteral("rect")), 4);
            const QList<qreal> src = numbers(o.value(QStringLiteral("source")), 4);
            if (r.isEmpty() || (o.contains(QStringLiteral("source")) && src.isEmpty()))
                continue;
            it.shape = Item::Image;
            it.text = o.value(QStringLiteral("image")).toString().left(200); // le nom de la ressource
            it.rect = QRectF(r[0], r[1], r[2], r[3]);
            if (!src.isEmpty())
                it.source = QRectF(src[0], src[1], src[2], src[3]);
        } else if (o.contains(QStringLiteral("rect"))) {
            const QList<qreal> r = numbers(o.value(QStringLiteral("rect")), 4);
            if (r.isEmpty())
                continue;
            it.shape = Item::Rect;
            it.rect = QRectF(r[0], r[1], r[2], r[3]);
            it.text = o.value(QStringLiteral("text")).toString().left(200);
            it.textColor = color(o.value(QStringLiteral("textColor")).toString(QStringLiteral("ink")));
            it.textSize = o.value(QStringLiteral("textSize")).toDouble(r[3] * 0.5);
        } else if (o.contains(QStringLiteral("circle"))) {
            const QList<qreal> c = numbers(o.value(QStringLiteral("circle")), 3);
            if (c.isEmpty())
                continue;
            it.shape = Item::Circle;
            it.rect = QRectF(c[0] - c[2], c[1] - c[2], 2 * c[2], 2 * c[2]);
        } else if (o.contains(QStringLiteral("line"))) {
            const QList<qreal> l = numbers(o.value(QStringLiteral("line")), 4);
            if (l.isEmpty())
                continue;
            it.shape = Item::Line;
            it.line = QLineF(l[0], l[1], l[2], l[3]);
        } else if (o.contains(QStringLiteral("path"))) {
            const QJsonArray points = o.value(QStringLiteral("path")).toArray();
            if (points.size() > MaxItems)
                continue;
            for (const QJsonValue &pt : points) {
                const QList<qreal> xy = numbers(pt, 2);
                if (xy.isEmpty())
                    break;
                it.points << QPointF(xy[0], xy[1]);
            }
            if (it.points.size() != points.size() || it.points.size() < 2)
                continue;
            it.shape = Item::Path;
        } else if (o.contains(QStringLiteral("text"))) {
            const QList<qreal> at = numbers(o.value(QStringLiteral("at")), 2);
            if (at.isEmpty())
                continue;
            it.shape = Item::Text;
            it.rect = QRectF(at[0], at[1], 0, 0);
            it.text = o.value(QStringLiteral("text")).toString().left(200);
            it.textColor = color(o.value(QStringLiteral("color")).toString(QStringLiteral("ink")));
            it.textSize = o.value(QStringLiteral("size")).toDouble(m_size.height() / 30);
        } else {
            continue;
        }
        it.textSize = qBound(0.0, it.textSize, m_size.height());
        m_items.append(it);
    }
    update();
}

QSize AppView::sizeHint() const
{
    if (m_size.isEmpty())
        return {380, 380};
    // La scène à sa taille logique, ramenée dans des proportions raisonnables pour une fenêtre
    const qreal scale = qMin(1.0, 560 / qMax(m_size.width(), m_size.height()));
    return (m_size * qMax(scale, 0.0)).toSize().expandedTo(minimumSizeHint());
}

QTransform AppView::fitTransform() const
{
    if (m_size.isEmpty())
        return {};
    const qreal scale = qMin(width() / m_size.width(), height() / m_size.height());
    QTransform t;
    t.translate((width() - m_size.width() * scale) / 2, (height() - m_size.height() * scale) / 2);
    t.scale(scale, scale);
    return t;
}

QTransform AppView::transform() const
{
    return fitTransform() * QTransform::fromScale(m_zoom, m_zoom) * QTransform::fromTranslate(m_pan.x(), m_pan.y());
}

void AppView::clampPan()
{
    if (m_zoom <= 1) {
        m_zoom = 1;
        m_pan = {};
        return;
    }
    // La scène zoomée : bord contre bord quand elle dépasse, centrée sinon
    const QRectF r = fitTransform().mapRect(QRectF(QPointF(), m_size));
    const auto clamp = [this](qreal pan, qreal low, qreal high, qreal extent) {
        const qreal size = (high - low) * m_zoom;
        if (size <= extent)
            return (extent - size) / 2 - low * m_zoom;
        return qBound(extent - high * m_zoom, pan, -low * m_zoom);
    };
    m_pan = {clamp(m_pan.x(), r.left(), r.right(), width()), clamp(m_pan.y(), r.top(), r.bottom(), height())};
}

void AppView::zoomAt(const QPointF &pos, qreal zoom)
{
    const QPointF anchor = (pos - m_pan) / m_zoom;
    m_zoom = qBound<qreal>(1, zoom, MaxZoom);
    m_pan = pos - anchor * m_zoom;
    clampPan();
    update();
}

void AppView::wheelEvent(QWheelEvent *e)
{
    const QPoint angle = e->angleDelta();
    if (e->modifiers() & Qt::ControlModifier) { // un cran (120) : × 1,2 environ
        zoomAt(e->position(), m_zoom * std::pow(1.0015, angle.y()));
        e->accept();
        return;
    }
    if (m_zoom <= 1) { // rien à déplacer : la fenêtre en fait ce qu'elle veut
        QWidget::wheelEvent(e);
        return;
    }
    QPointF step = e->pixelDelta().isNull() ? QPointF(angle) / 2 : QPointF(e->pixelDelta()); // un cran : 60 pixels
    if ((e->modifiers() & Qt::ShiftModifier) && qFuzzyIsNull(step.x()))
        step = {step.y(), 0};
    m_pan += step;
    clampPan();
    update();
    e->accept();
}

void AppView::resizeEvent(QResizeEvent *e)
{
    QWidget::resizeEvent(e);
    clampPan();
}

bool AppView::event(QEvent *e)
{
    switch (e->type()) {
    case QEvent::TouchBegin:
    case QEvent::TouchUpdate:
    case QEvent::TouchEnd:
    case QEvent::TouchCancel:
        touch(static_cast<QTouchEvent *>(e));
        e->accept();
        return true;
    case QEvent::NativeGesture: { // pincement d'un pavé tactile (macOS)
        const auto *g = static_cast<QNativeGestureEvent *>(e);
        if (g->gestureType() != Qt::ZoomNativeGesture)
            return QWidget::event(e);
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
        zoomAt(g->position(), m_zoom * (1 + g->value()));
#else
        zoomAt(g->localPos(), m_zoom * (1 + g->value()));
#endif
        e->accept();
        return true;
    }
    default:
        return QWidget::event(e);
    }
}

void AppView::touch(QTouchEvent *e)
{
    const QList<Finger> all = fingers(e);
    QList<QPointF> down;
    for (const Finger &f : all)
        if (f.state != Finger::Released)
            down << f.pos;
    if (e->type() == QEvent::TouchCancel)
        down.clear();
    if (!m_pinching && down.size() >= 2) { // un deuxième doigt : le geste d'un doigt est abandonné
        m_pinching = true;
        m_longPress.stop();
        m_pending.clear();
        m_dragged.clear();
        m_pinchDistance = 0;
    }
    if (m_pinching) {
        if (down.isEmpty()) { // tous levés
            m_pinching = false;
            m_flagged = false;
            return;
        }
        if (down.size() < 2)
            return; // un doigt reste : il ne joue pas
        const QPointF center = (down[0] + down[1]) / 2;
        const qreal distance = QLineF(down[0], down[1]).length();
        if (m_pinchDistance <= 0) { // début, ou de nouveau deux doigts
            m_pinchDistance = qMax<qreal>(distance, 1);
            m_pinchZoom = m_zoom;
            m_pinchAnchor = (center - m_pan) / m_zoom;
            return;
        }
        m_zoom = qBound<qreal>(1, m_pinchZoom * distance / m_pinchDistance, MaxZoom);
        m_pan = center - m_pinchAnchor * m_zoom; // le point pincé reste sous les doigts
        clampPan();
        update();
        return;
    }
    if (all.isEmpty())
        return;
    const Finger &f = all.first();
    switch (f.state) {
    case Finger::Pressed:
        pressAt(f.pos);
        break;
    case Finger::Moved:
        moveAt(f.pos, true);
        break;
    case Finger::Released:
        releaseAt(f.pos);
        break;
    case Finger::Still:
        break;
    }
}

QPointF AppView::itemCenter(const QString &id) const
{
    for (int i = int(m_items.size()) - 1; i >= 0; --i)
        if (m_items.at(i).id == id)
            return transform().map(m_items.at(i).rect.center());
    return {};
}

void AppView::paintEvent(QPaintEvent *)
{
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing);
    p.setRenderHint(QPainter::SmoothPixmapTransform); // images agrandies
    const QColor background = color(m_scene.value(QStringLiteral("background")).toString());
    if (background.isValid())
        p.fillRect(rect(), background);
    if (m_size.isEmpty())
        return;
    p.setTransform(transform());
    auto pen = [](const Item &it, const QColor &c, qreal w) {
        if (!c.isValid() || w <= 0)
            return QPen(Qt::NoPen);
        QPen out(c, w);
        if (it.dash)
            out.setStyle(Qt::DashLine);
        return out;
    };
    auto brush = [](const Item &it) {
        if (!it.fill.isValid())
            return QBrush(Qt::NoBrush);
        if (!it.gradientEdge.isValid())
            return QBrush(it.fill);
        const qreal r = it.rect.width() / 2;
        QRadialGradient g(it.rect.center() - QPointF(r / 3, r / 3), r * 1.3);
        g.setColorAt(0, it.fill);
        g.setColorAt(1, it.gradientEdge);
        return QBrush(g);
    };
    // Texte : à sa taille en pixels (une police n'a que des tailles entières : en unités logiques, 0,32 deviendrait 0 ou
    // 1), dans la boîte ramenée en pixels
    const QTransform toPixels = transform();
    const qreal scale = toPixels.m11();
    auto drawText = [&p, &toPixels, scale, this](const QRectF &box, const Item &it) {
        const int pixels = qRound(it.textSize * scale);
        if (it.text.isEmpty() || pixels < 1)
            return;
        QFont f = ChatStyle::withSymbols(font()); // ⌫ de Lettro
        f.setBold(it.bold);
        f.setPixelSize(pixels);
        p.save();
        p.resetTransform();
        p.setFont(f);
        p.setPen(it.textColor.isValid() ? it.textColor : QColor(Qt::black));
        // Boîte assez grande autour d'un point : le texte y est centré, sans retour à la ligne
        const QRectF area = box.isEmpty() ? QRectF(toPixels.map(box.center()) - QPointF(1e4, pixels), QSizeF(2e4, 2 * pixels))
                                          : toPixels.mapRect(box);
        p.drawText(area, Qt::AlignCenter | Qt::TextSingleLine, it.text);
        p.restore();
    };
    for (const Item &it : m_items) {
        if (it.hoverOnly && it.id != m_hovered)
            continue;
        p.setOpacity(it.opacity);
        switch (it.shape) {
        case Item::Rect:
            p.setPen(pen(it, it.stroke, it.width));
            p.setBrush(brush(it));
            p.drawRoundedRect(it.rect, it.radius, it.radius);
            drawText(it.rect, it);
            break;
        case Item::Circle:
            p.setPen(pen(it, it.stroke, it.width));
            p.setBrush(brush(it));
            p.drawEllipse(it.rect);
            break;
        case Item::Line:
        case Item::Path: {
            QPen line = pen(it, it.stroke.isValid() ? it.stroke : color(QStringLiteral("ink")), it.width);
            if (it.round) {
                line.setCapStyle(Qt::RoundCap);
                line.setJoinStyle(Qt::RoundJoin);
            }
            p.setPen(line);
            p.setBrush(Qt::NoBrush);
            if (it.shape == Item::Line)
                p.drawLine(it.line);
            else
                p.drawPolyline(it.points);
            break;
        }
        case Item::Text:
            drawText(it.rect, it);
            break;
        case Item::Image: {
            const QImage img = image(it.text);
            if (img.isNull())
                break;
            const QRectF source = it.source.isEmpty() ? QRectF(img.rect()) : it.source.intersected(QRectF(img.rect()));
            if (!source.isEmpty())
                p.drawImage(it.rect, img, source);
            break;
        }
        }
    }
}

QString AppView::itemAt(const QPointF &pixel) const
{
    bool invertible = false;
    const QPointF pos = transform().inverted(&invertible).map(pixel);
    if (m_size.isEmpty() || !invertible)
        return {};
    for (int i = int(m_items.size()) - 1; i >= 0; --i) { // le dernier dessiné est au-dessus
        const Item &it = m_items.at(i);
        if (it.id.isEmpty())
            continue;
        if ((it.shape == Item::Rect || it.shape == Item::Image) && it.rect.contains(pos))
            return it.id;
        if (it.shape == Item::Circle) {
            QPainterPath path;
            path.addEllipse(it.rect);
            if (path.contains(pos))
                return it.id;
        }
    }
    return {};
}

void AppView::mousePressEvent(QMouseEvent *e)
{
    if (e->button() == Qt::RightButton) { // le drapeau du démineur
        const QString id = itemAt(e->pos());
        if (!id.isEmpty())
            emit itemFlagged(id);
        return;
    }
    if (e->button() == Qt::LeftButton)
        pressAt(positionOf(e));
}

void AppView::pressAt(const QPointF &pos)
{
    m_tracking = TouchMode::enabled() && m_swipeScene;
    m_swiping = false;
    m_pressPos = pos;
    m_dragged = itemAt(pos);
    if (m_dragged.isEmpty())
        return;
    if (TouchMode::enabled()) { // appui long possible : le clic attend
        m_pending = m_dragged;
        m_flagged = false;
        m_longPress.start();
        return;
    }
    emit itemClicked(m_dragged);
}

void AppView::mouseReleaseEvent(QMouseEvent *e)
{
    releaseAt(positionOf(e));
}

void AppView::releaseAt(const QPointF &pos)
{
    m_longPress.stop();
    m_flagged = false;
    const bool swiped = std::exchange(m_tracking, false) && QLineF(m_pressPos, pos).length() >= SwipePx;
    if (swiped || std::exchange(m_swiping, false)) {
        m_pending.clear();
        const QPointF d = pos - m_pressPos;
        if (qAbs(d.x()) >= SwipePx || qAbs(d.y()) >= SwipePx) // le sens dominant ; revenu au départ : rien
            emit keyPressed(qAbs(d.x()) > qAbs(d.y()) ? (d.x() > 0 ? QStringLiteral("ArrowRight")
                                                                    : QStringLiteral("ArrowLeft"))
                                                       : (d.y() > 0 ? QStringLiteral("ArrowDown")
                                                                    : QStringLiteral("ArrowUp")),
                            QString());
        return;
    }
    if (!m_pending.isEmpty())
        emit itemClicked(std::exchange(m_pending, QString()));
}

void AppView::leaveEvent(QEvent *)
{
    if (!m_hovered.isEmpty()) {
        m_hovered.clear();
        update();
    }
}

void AppView::mouseMoveEvent(QMouseEvent *e)
{
    moveAt(positionOf(e), e->buttons() & Qt::LeftButton);
}

void AppView::moveAt(const QPointF &pos, bool pressed)
{
    const QString id = itemAt(pos);
    if (id != m_hovered) {
        m_hovered = id;
        update();
    }
    if (!pressed || m_flagged)
        return;
    if (m_tracking) { // scène "swipe" : le doigt glisse, une flèche au relâchement, pas de trait
        if (!m_swiping && QLineF(m_pressPos, pos).length() >= SwipePx) {
            m_swiping = true;
            m_longPress.stop();
            m_pending.clear();
        }
        return;
    }
    if (id.isEmpty() || id == m_dragged)
        return;
    if (!m_pending.isEmpty()) { // le doigt glisse : c'était un clic, le trait commence
        m_longPress.stop();
        emit itemClicked(std::exchange(m_pending, QString()));
    }
    m_dragged = id;
    emit itemDragged(id);
}

void AppView::keyPressEvent(QKeyEvent *e)
{
    static const QHash<int, QString> named{
        {Qt::Key_Return, QStringLiteral("Enter")},        {Qt::Key_Enter, QStringLiteral("Enter")},
        {Qt::Key_Backspace, QStringLiteral("Backspace")}, {Qt::Key_Delete, QStringLiteral("Delete")},
        {Qt::Key_Left, QStringLiteral("ArrowLeft")},      {Qt::Key_Right, QStringLiteral("ArrowRight")},
        {Qt::Key_Up, QStringLiteral("ArrowUp")},          {Qt::Key_Down, QStringLiteral("ArrowDown")},
        {Qt::Key_Space, QStringLiteral("Space")},
    };
    const QString key = named.value(e->key());
    const QString text = e->text().left(4);
    const bool printable = !text.isEmpty() && text.at(0).isPrint();
    if (key.isEmpty() && !printable) {
        QWidget::keyPressEvent(e); // Échap, Tab… : à la fenêtre
        return;
    }
    emit keyPressed(key, printable ? text : QString());
}
