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
        {"crystal_drop", {"crystaleye", "mx", "crystallisation/drop-class"}}, // or drop-hit, uv-drop-class: recordExamples(),
        {"loop_centring", {"scouteum", "mx", "xray/loop-centring"}},
        {"xray_centring", {"scouteum", "mx", "xray/xray-centring"}},
        {"diffraction_class", {"scouteum", "mx", "xray/diffraction-class"}},
        {"data_collection", {"scouteum", "mx", "xray/data-collection"}},
        {"crystal_volume", {"scouteum", "mx", "xray/crystal-volume"}},
        {"cryoem_atlas", {"cryoem", "cryoem", "processing/atlas"}},
        {"cryoem_square", {"cryoem", "cryoem", "processing/square"}},
        {"cryoem_hole", {"cryoem", "cryoem", "processing/hole"}},
        {"cryoem_micrograph", {"cryoem", "cryoem", "processing/micrograph"}},
        {"beam_centring", {"temcontrol", "cryoem", "alignment/centering"}},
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

// The imaging settings a case may send in acquisition: an allowlist by case group (mff-ai, 12/12/2026), so that a
// sample or construct name under a neutral key never leaves Nucleo. Keys match without case; values are numbers or
// true/false, and text only for the keys in kTextKeys (at most 32 characters of letters, digits, space, _ . + -).
const QStringList &allowedKeys(const QString &caseName)
{
    static const QStringList crystallisation{
        "imaging", "light", "uv", "zoom", "focus", "exposure_ms", "exposure_s", "exposure", "z_slices", "slices", "binning",
        "inspection", "inspection_number", "days_since_setup", "temperature", "temperature_c", "temperature_k", "wavelength_nm"};
    static const QStringList xray{
        "zoom", "light", "exposure_ms", "exposure_s", "exposure", "binning", "wavelength", "wavelength_a", "energy_ev", "energy_kev",
        "transmission", "transmission_percent", "beam_size_um", "beam_width_um", "beam_height_um", "flux", "oscillation_deg",
        "omega_deg", "phi_deg", "kappa_deg", "chi_deg", "detector_distance_mm", "resolution_a", "temperature", "temperature_k"};
    static const QStringList cryoem{
        "magnification", "pixel_size_a", "pixel_size_nm", "binning", "exposure_s", "exposure_ms", "dose", "dose_e_a2",
        "defocus_um", "voltage_kv", "spot_size", "intensity", "c2_aperture_um", "objective_aperture_um", "tilt_deg", "frames",
        "temperature", "temperature_k"};
    static const QStringList none;
    if (caseName == QLatin1String("crystal_drop")) return crystallisation;
    if (caseName.startsWith(QLatin1String("cryoem_")) || caseName == QLatin1String("beam_centring")) return cryoem;
    if (!bankTarget(caseName).source.isEmpty()) return xray;
    return none;
}

void addAllowed(const QString &caseName, const QJsonObject &from, QJsonObject *to)
{
    static const QStringList kTextKeys{"imaging", "light"};
    static const QRegularExpression text(QStringLiteral("^[A-Za-z0-9 _.+-]{1,32}$"));
    const QStringList &keys = allowedKeys(caseName);
    for (auto it = from.begin(); it != from.end(); ++it) {
        const QString k = it.key().toLower();
        if (!keys.contains(k) || to->contains(k)) continue;
        const QJsonValue v = it.value();
        if (v.isDouble() || v.isBool() || (v.isString() && kTextKeys.contains(k) && text.match(v.toString()).hasMatch())) to->insert(k, v);
    }
}

// A box the bank accepts: at least 1 px wide and high (it refuses an empty box), inside the image.
QJsonObject box(double x, double y, double w, double h, double W, double H)
{
    w = std::min(std::max(w, 1.0), W);
    h = std::min(std::max(h, 1.0), H);
    x = std::max(0.0, std::min(x, W - w));
    y = std::max(0.0, std::min(y, H - h));
    return {{"x", px(x)}, {"y", px(y)}, {"w", px(w)}, {"h", px(h)}};
}

// A crystal_drop record's answer (mff-ai, 12/12/2026): its "class" is a hit / no-hit answer (CrystalEye's MARCO, or
// "Positive Hit" / "Negative Hit" for UV) -> 1 / -1; else its detailed class ("class", else "score_label": clear,
// precipitate, needles, crystals, ...) in *detailed -> 0; else (a score only) -> 0 with *detailed empty.
int dropAnswer(const QJsonObject &rec, QString *detailed)
{
    const QString c = rec.value("class").toString().trimmed().toLower().replace(QLatin1Char('_'), QLatin1Char(' '));
    static const QStringList hit{"crystals", "crystal", "hit", "yes", "positive hit", "positive"},
        noHit{"no crystals", "no crystal", "no hit", "no", "miss", "negative hit", "negative"};
    if (hit.contains(c)) return 1;
    if (noHit.contains(c)) return -1;
    // The bank's class: letters, digits, space, _ . + -, up to 40 characters.
    static const QRegularExpression bad(QStringLiteral("[^A-Za-z0-9 _.+-]"));
    QString d = rec.value("class").toString().isEmpty() ? rec.value("score_label").toString() : rec.value("class").toString();
    *detailed = d.replace(bad, QStringLiteral(" ")).simplified().left(40).trimmed();
    return 0;
}

// A UV image of a drop (CrystalEye's UV imaging): its own task (mff-ai, 12/12/2026).
bool isUv(const QJsonObject &rec, const QJsonObject &img)
{
    for (const QJsonObject &o : {img.value("meta").toObject(), rec.value("subject").toObject()})
        for (const char *k : {"imaging", "light"})
            if (o.value(QLatin1String(k)).toString().contains(QLatin1String("uv"), Qt::CaseInsensitive)) return true;
    return false;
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
    const bool drop = rec.value("case").toString() == QLatin1String("crystal_drop");
    QString detailed;
    const int answer = drop ? dropAnswer(rec, &detailed) : 0;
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
                e = box(m.value("x").toDouble() * sx, m.value("y").toDouble() * sy, m.value("w").toDouble() * sx, m.value("h").toDouble() * sy, W, H);
            } else if (kind == QLatin1String("polygon")) {
                // The bank has no outlines: a polygon goes as its bounding box.
                double x0 = 1e300, y0 = 1e300, x1 = -1e300, y1 = -1e300;
                for (const auto &p : m.value("points").toArray()) {
                    const double x = p.toArray().at(0).toDouble() * sx, y = p.toArray().at(1).toDouble() * sy;
                    x0 = std::min(x0, x); y0 = std::min(y0, y); x1 = std::max(x1, x); y1 = std::max(y1, y);
                }
                if (x1 < x0) continue;
                e = box(x0, y0, x1 - x0, y1 - y0, W, H);
            } else {
                continue;
            }
            if (!m.value("label").toString().isEmpty()) e.insert("class", m.value("label").toString());
            (kind == QLatin1String("point") ? points : boxes).append(e);
        }
        // crystal_drop (mff-ai, 12/12/2026): every UV image -> uv-drop-class (hit / no-hit as "Positive Hit" /
        // "Negative Hit", CrystalEye's names; a detailed class as it is); a visible image's hit / no-hit -> drop-hit as
        // "Crystals" / "No crystals", its detailed class -> drop-class, a score only -> drop-hit.
        QString cls = rec.value("class").toString(), task = t.task;
        if (drop) {
            const bool uv = isUv(rec, img);
            cls = answer == 1 ? (uv ? QStringLiteral("Positive Hit") : QStringLiteral("Crystals"))
                  : answer == -1 ? (uv ? QStringLiteral("Negative Hit") : QStringLiteral("No crystals")) : detailed;
            task = uv ? QStringLiteral("crystallisation/uv-drop-class")
                   : (answer != 0 || detailed.isEmpty()) ? QStringLiteral("crystallisation/drop-hit") : QStringLiteral("crystallisation/drop-class");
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
        QJsonObject ex{{"schemaVersion", 1}, {"area", t.area}, {"task", task}, {"session", session(rec)},
                       {"labelledBy", person ? "person" : "auto"}};
        QString date = day(img.value("time"));
        if (date.isEmpty()) date = day(rec.value("time"));
        if (date.isEmpty()) date = day(rec.value("created"));
        if (!date.isEmpty()) ex.insert("date", date);
        if (!instrument.isEmpty()) ex.insert("instrument", QJsonObject{{"name", instrument}});
        QJsonObject acq;
        addAllowed(rec.value("case").toString(), img.value("meta").toObject(), &acq);
        addAllowed(rec.value("case").toString(), rec.value("subject").toObject(), &acq);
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
