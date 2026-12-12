#include "TrainingBank.h"

#include <QBuffer>
#include <QImage>
#include <QImageReader>
#include <QJsonArray>
#include <QRegularExpression>
#include <QtEndian>
#include <cmath>

namespace nucleo {

BankTarget bankTarget(const QString &c)
{
    // docs/ai-examples.md §8: the sources and prefixes mff-ai's bank accepts (crystaleye mx/crystallisation, scouteum
    // mx/xray, temcontrol cryoem/alignment, cryoem cryoem/processing).
    static const QHash<QString, BankTarget> map{
        {"crystal_drop", {"crystaleye", "mx", "crystallisation/drop-score"}},
        {"loop_centring", {"scouteum", "mx", "xray/loop-centring"}},
        {"xray_centring", {"scouteum", "mx", "xray/xray-centring"}},
        {"diffraction_class", {"scouteum", "mx", "xray/diffraction-class"}},
        {"data_collection", {"scouteum", "mx", "xray/data-collection"}},
        {"crystal_volume", {"scouteum", "mx", "xray/crystal-volume"}},
        {"cryoem_atlas", {"cryoem", "cryoem", "processing/atlas"}},
        {"cryoem_square", {"cryoem", "cryoem", "processing/square"}},
        {"cryoem_hole", {"cryoem", "cryoem", "processing/hole"}},
        {"cryoem_micrograph", {"cryoem", "cryoem", "processing/micrograph"}},
        {"beam_centring", {"temcontrol", "cryoem", "alignment/beam-centring"}},
    };
    return map.value(c);
}

namespace {

double px(double v) { return std::round(v * 100.0) / 100.0; }

// YYYY-MM-DD from an ISO time, or empty.
QString day(const QJsonValue &v)
{
    static const QRegularExpression re(QStringLiteral("^\\d{4}-\\d{2}-\\d{2}"));
    const QString s = v.toString();
    return re.match(s).hasMatch() ? s.left(10) : QString();
}

// The session the image belongs to: the source's own key, which the bank turns into its code (docs/ai-examples.md §8).
QString session(const QJsonObject &rec)
{
    const QJsonObject s = rec.value("subject").toObject();
    auto text = [&](const char *k) {
        const QJsonValue v = s.value(QLatin1String(k));
        return v.isString() ? v.toString() : v.isDouble() ? QString::number(v.toDouble(), 'g', 15) : QString();
    };
    if (!text("session").isEmpty()) return text("session");
    if (!text("barcode").isEmpty()) // a plate inspection
        return text("imaging_date").isEmpty() ? text("barcode") : text("barcode") + QLatin1Char('/') + text("imaging_date");
    if (!text("mount_id").isEmpty()) return text("mount_id");
    const QString key = rec.value("key").toString();
    return key.isEmpty() ? rec.value("id").toString() : key;
}

// Scalar fields with a name the bank accepts; the bank drops what may identify (docs/ai-examples.md §8).
void addScalars(const QJsonObject &from, QJsonObject *to)
{
    static const QRegularExpression name(QStringLiteral("^[A-Za-z0-9_.-]{1,64}$"));
    for (auto it = from.begin(); it != from.end() && to->size() < 100; ++it) {
        if (!name.match(it.key()).hasMatch() || to->contains(it.key())) continue;
        const QJsonValue v = it.value();
        if (v.isDouble() || v.isBool() || (v.isString() && !v.toString().isEmpty() && v.toString().size() <= 64)) to->insert(it.key(), v);
    }
}

}

QList<BankExample> recordExamples(const QJsonObject &rec, QStringList *notes)
{
    QList<BankExample> out;
    const BankTarget t = bankTarget(rec.value("case").toString());
    if (t.source.isEmpty()) {
        notes->append(QStringLiteral("case %1 has no place in the bank").arg(rec.value("case").toString()));
        return out;
    }
    const QJsonArray images = rec.value("images").toArray();
    const QJsonArray marks = rec.value("marks").toArray();
    const QString cls = rec.value("class").toString();
    QJsonObject values;
    if (rec.value("score").isDouble()) values.insert("score", rec.value("score").toDouble());
    const QJsonObject validation = rec.value("validation").toObject();
    const bool person = !rec.value("marked_by").toString().isEmpty() || validation.value("status").toString() == QLatin1String("edited")
                        || validation.value("status").toString() == QLatin1String("validated");
    const QString instrument = rec.value("source").toObject().value("instrument").toString();
    for (int i = 0; i < images.size(); ++i) {
        const QJsonObject img = images.at(i).toObject();
        const double W = img.value("width").toDouble(), H = img.value("height").toDouble();
        if (W <= 0 || H <= 0) {
            notes->append(QStringLiteral("image %1: size not known").arg(i));
            continue;
        }
        QJsonArray points, boxes;
        for (const auto &mv : marks) {
            const QJsonObject m = mv.toObject();
            if (m.value("image").toInt(-1) != i) continue;
            const bool frac = m.value("units").toString(QStringLiteral("fraction")) == QLatin1String("fraction");
            const double sx = frac ? W : 1, sy = frac ? H : 1;
            const QString kind = m.value("kind").toString();
            QJsonObject e;
            if (kind == QLatin1String("point")) {
                e = {{"x", px(m.value("x").toDouble() * sx)}, {"y", px(m.value("y").toDouble() * sy)}};
            } else if (kind == QLatin1String("box")) {
                e = {{"x", px(m.value("x").toDouble() * sx)}, {"y", px(m.value("y").toDouble() * sy)},
                     {"w", px(m.value("w").toDouble() * sx)}, {"h", px(m.value("h").toDouble() * sy)}};
            } else if (kind == QLatin1String("polygon")) {
                // The bank has no outlines: a polygon goes as its bounding box.
                double x0 = 1e300, y0 = 1e300, x1 = -1e300, y1 = -1e300;
                for (const auto &p : m.value("points").toArray()) {
                    const double x = p.toArray().at(0).toDouble() * sx, y = p.toArray().at(1).toDouble() * sy;
                    x0 = std::min(x0, x); y0 = std::min(y0, y); x1 = std::max(x1, x); y1 = std::max(y1, y);
                }
                if (x1 < x0) continue;
                e = {{"x", px(x0)}, {"y", px(y0)}, {"w", px(x1 - x0)}, {"h", px(y1 - y0)}};
            } else {
                continue;
            }
            if (!m.value("label").toString().isEmpty()) e.insert("class", m.value("label").toString());
            (kind == QLatin1String("point") ? points : boxes).append(e);
        }
        QList<QPair<QString, QJsonObject>> labels;
        auto withValues = [&](QJsonObject l) {
            if (!values.isEmpty()) l.insert("values", values);
            return l;
        };
        if (!points.isEmpty()) labels.append({"points", withValues({{"kind", "points"}, {"units", "px"}, {"points", points}})});
        if (!boxes.isEmpty()) labels.append({"boxes", withValues({{"kind", "boxes"}, {"units", "px"}, {"boxes", boxes}})});
        if (!cls.isEmpty()) labels.append({"classes", withValues({{"kind", "classes"}, {"class", cls}})});
        if (labels.isEmpty() && !values.isEmpty()) labels.append({"values", QJsonObject{{"kind", "values"}, {"values", values}}});
        if (labels.isEmpty()) {
            notes->append(QStringLiteral("image %1: no label (no marks, class or score)").arg(i));
            continue;
        }
        QJsonObject ex{{"schemaVersion", 1}, {"area", t.area}, {"task", t.task}, {"session", session(rec)},
                       {"labelledBy", person ? "person" : "auto"}};
        QString date = day(img.value("time"));
        if (date.isEmpty()) date = day(rec.value("time"));
        if (date.isEmpty()) date = day(rec.value("created"));
        if (!date.isEmpty()) ex.insert("date", date);
        if (!instrument.isEmpty()) ex.insert("instrument", QJsonObject{{"name", instrument}});
        QJsonObject acq;
        addScalars(img.value("meta").toObject(), &acq);
        addScalars(rec.value("subject").toObject(), &acq);
        if (!acq.isEmpty()) ex.insert("acquisition", acq);
        for (const auto &l : std::as_const(labels)) {
            QJsonObject e = ex;
            e.insert("label", l.second);
            out.append({i, l.first, e});
        }
    }
    return out;
}

bool bankImage(QByteArray *bytes)
{
    if (!bytes->startsWith("RIFF") || bytes->mid(8, 4) != "WEBP") return true;
    QImage img;
    if (!img.loadFromData(*bytes)) return false;
    QBuffer buf;
    buf.open(QIODevice::WriteOnly);
    if (!img.save(&buf, "PNG")) return false;
    *bytes = buf.data();
    return true;
}

bool imageSize(const QByteArray &bytes, int *width, int *height)
{
    if (bytes.size() >= 1024 && bytes.mid(208, 4) == "MAP ") { // MRC: nx, ny are the first two 32-bit words
        const bool le = (uchar(bytes.at(212)) & 0xF0) != 0x10; // machine stamp 0x44 0x44 (LE) or 0x11 0x11 (BE)
        const auto word = [&](int at) {
            const auto *p = reinterpret_cast<const uchar *>(bytes.constData() + at);
            return le ? qFromLittleEndian<qint32>(p) : qFromBigEndian<qint32>(p);
        };
        *width = word(0);
        *height = word(4);
        return *width > 0 && *height > 0;
    }
    QBuffer buf;
    buf.setData(bytes);
    buf.open(QIODevice::ReadOnly);
    QImageReader reader(&buf);
    const QSize s = reader.size();
    if (!s.isValid()) return false;
    *width = s.width();
    *height = s.height();
    return true;
}

}
