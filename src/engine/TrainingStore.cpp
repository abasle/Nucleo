#include "TrainingStore.h"

#include "nucleo/core/JsonFile.h"
#include "nucleo/core/Time.h"
#include "nucleo/core/TrainingCases.h"

#include <QBuffer>
#include <QCryptographicHash>
#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>
#include <QImage>
#include <QImageReader>
#include <QJsonDocument>
#include <QMap>
#include <QRegularExpression>
#include <QSaveFile>
#include <QSet>
#include <QSqlDatabase>
#include <QSqlError>
#include <QSqlQuery>
#include <QUuid>
#include <algorithm>
#include <cmath>
#include <vector>

namespace nucleo {

namespace {
constexpr int kFormat = 1;
constexpr int kMaxImages = 5000;
constexpr int kMaxEvents = 100000;
constexpr int kMaxMarks = 10000;
constexpr int kMaxLinks = 1000;
constexpr qsizetype kMaxImageMeta = 16 * 1024;
constexpr qsizetype kMaxEvent = 32 * 1024;
constexpr qsizetype kMaxData = 1024 * 1024;
constexpr qsizetype kMaxMarkData = 16 * 1024;
constexpr qsizetype kMaxChunk = 192 * 1024;
constexpr qint64 kMaxPixels = 400LL * 1000 * 1000;
constexpr qint64 kSweepAfterMs = 24LL * 3600 * 1000;
const QStringList kFields{"subject", "time", "images", "marks", "score", "score_label", "class", "data", "links", "complete"};
// A writer's change to one of these sends a checked record back to "unchecked" (§3.5).
const QStringList kReviewed{"subject", "images", "marks", "score", "score_label", "class"};

QByteArray compact(const QJsonValue &v)
{
    if (v.isObject()) return QJsonDocument(v.toObject()).toJson(QJsonDocument::Compact);
    if (v.isArray()) return QJsonDocument(v.toArray()).toJson(QJsonDocument::Compact);
    return QJsonDocument(QJsonArray{v}).toJson(QJsonDocument::Compact);
}
QString sha256Hex(const QByteArray &b) { return QString::fromLatin1(QCryptographicHash::hash(b, QCryptographicHash::Sha256).toHex()); }
QString hashValue(const QJsonValue &v) { return sha256Hex(compact(v)); }
bool isSha256(const QString &s)
{
    static const QRegularExpression re(QStringLiteral("^[0-9a-f]{64}$"));
    return re.match(s).hasMatch();
}
bool isId(const QString &s)
{
    static const QRegularExpression re(QStringLiteral("^[0-9a-f]{8}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{12}$"));
    return re.match(s).hasMatch();
}
bool plainName(const QString &s, int max = 32)
{
    static const QRegularExpression re(QStringLiteral("^[a-z0-9_]+$"));
    return !s.isEmpty() && s.size() <= max && re.match(s).hasMatch();
}
bool subjectKey(const QString &s)
{
    static const QRegularExpression re(QStringLiteral("^[A-Za-z0-9_][A-Za-z0-9_.-]{0,63}$"));
    return re.match(s).hasMatch();
}
bool noControl(const QString &s)
{
    for (const QChar c : s)
        if (c.category() == QChar::Other_Control) return false;
    return true;
}
QStringList strings(const QJsonValue &v)
{
    QStringList out;
    for (const auto &x : v.toArray()) out << x.toString();
    return out;
}
Result bad(const QString &m, const QJsonObject &d = {}) { return Result::fail(400, QStringLiteral("bad_request"), m, d); }
Result notFound(const QString &m) { return Result::fail(404, QStringLiteral("not_found"), m); }

bool readObj(const QString &path, QJsonObject *out)
{
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) return false;
    const QJsonDocument d = QJsonDocument::fromJson(f.readAll());
    if (!d.isObject()) return false;
    *out = d.object();
    return true;
}
bool writeBytes(const QString &path, const QByteArray &b)
{
    QSaveFile f(path);
    if (!f.open(QIODevice::WriteOnly)) return false;
    f.write(b);
    return f.commit();
}

struct Kind {
    QString type, ext;
};
// The image's real type, from its bytes.
bool kindOf(const QByteArray &format, Kind *k)
{
    const QByteArray f = format.toLower();
    if (f == "png") *k = {QStringLiteral("image/png"), QStringLiteral("png")};
    else if (f == "jpeg" || f == "jpg") *k = {QStringLiteral("image/jpeg"), QStringLiteral("jpg")};
    else if (f == "webp") *k = {QStringLiteral("image/webp"), QStringLiteral("webp")};
    else if (f == "tiff" || f == "tif") *k = {QStringLiteral("image/tiff"), QStringLiteral("tif")};
    else return false;
    return true;
}
QString extOf(const QString &type)
{
    if (type == QLatin1String("image/png")) return QStringLiteral("png");
    if (type == QLatin1String("image/jpeg")) return QStringLiteral("jpg");
    if (type == QLatin1String("image/webp")) return QStringLiteral("webp");
    return QStringLiteral("tif");
}

// A 16-bit greyscale image as 8 bits, stretched from its 2nd to its 98th percentile (§4.2).
QImage stretch16(const QImage &in)
{
    std::vector<quint64> hist(65536, 0);
    for (int y = 0; y < in.height(); ++y) {
        const auto *row = reinterpret_cast<const quint16 *>(in.constScanLine(y));
        for (int x = 0; x < in.width(); ++x) ++hist[row[x]];
    }
    const quint64 total = quint64(in.width()) * quint64(in.height());
    const quint64 lowCount = total * 2 / 100, highCount = total * 98 / 100;
    int lo = 0, hi = 65535;
    quint64 cum = 0;
    bool haveLo = false;
    for (int v = 0; v < 65536; ++v) {
        cum += hist[size_t(v)];
        if (!haveLo && cum > lowCount) { lo = v; haveLo = true; }
        if (cum >= highCount) { hi = v; break; }
    }
    if (hi <= lo) hi = lo + 1;
    QImage out(in.width(), in.height(), QImage::Format_Grayscale8);
    const double scale = 255.0 / double(hi - lo);
    for (int y = 0; y < in.height(); ++y) {
        const auto *row = reinterpret_cast<const quint16 *>(in.constScanLine(y));
        uchar *o = out.scanLine(y);
        for (int x = 0; x < in.width(); ++x) {
            const double v = (double(row[x]) - lo) * scale;
            o[x] = uchar(std::clamp(v, 0.0, 255.0));
        }
    }
    return out;
}
} // namespace

struct TrainingStore::Prepared {
    QString op, caseName, key;
    QJsonObject caseDef;
    bool skip = false;      // update with no record
    bool exists = false;
    QString id, folder;
    QJsonObject rec;        // the record after the write
    QStringList changed;    // fields whose value changed
    bool sentChanged = false; // only writer_sent changed
    QString previousStatus;
};

TrainingStore::TrainingStore(TrainingSettings settings)
    : m_settings(std::move(settings)), m_conn(QStringLiteral("nucleo-training-%1").arg(quintptr(this)))
{
}

TrainingStore::~TrainingStore()
{
    if (m_open) {
        { QSqlDatabase::database(m_conn).close(); }
        QSqlDatabase::removeDatabase(m_conn);
    }
}

bool TrainingStore::open(QString *error)
{
    const QString root = m_settings.root;
    for (const QString &d : {QStringLiteral("images"), QStringLiteral("previews"), QStringLiteral("incoming"), QStringLiteral("records")}) {
        if (!QDir().mkpath(root + QLatin1Char('/') + d)) {
            if (error) *error = QStringLiteral("[training] root %1: cannot make %2").arg(root, d);
            return false;
        }
    }
    QJsonObject fmt;
    const QString fmtPath = root + QStringLiteral("/format.json");
    if (QFileInfo::exists(fmtPath)) {
        if (!readObj(fmtPath, &fmt) || fmt.value("format").toInt() != kFormat) {
            if (error) *error = QStringLiteral("%1: not format %2 of the training store").arg(fmtPath).arg(kFormat);
            return false;
        }
    } else if (!writeJsonAtomic(fmtPath, {{"format", kFormat}}, error)) {
        return false;
    }
    const QString dbPath = root + QStringLiteral("/index.sqlite");
    const bool fresh = !QFileInfo::exists(dbPath);
    QSqlDatabase db = QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"), m_conn);
    db.setDatabaseName(dbPath);
    if (!db.open()) {
        if (error) *error = QStringLiteral("%1: %2").arg(dbPath, db.lastError().text());
        return false;
    }
    m_open = true;
    QSqlQuery q(db);
    const QStringList ddl{
        QStringLiteral("CREATE TABLE IF NOT EXISTS records (id TEXT PRIMARY KEY, case_name TEXT NOT NULL, key TEXT, revision INTEGER,"
                       " complete INTEGER, app TEXT, via TEXT, instrument TEXT, client TEXT, marked_by TEXT, status TEXT, time TEXT,"
                       " created TEXT, updated TEXT, subject TEXT, score INTEGER, class TEXT, image_count INTEGER, mark_count INTEGER, event_count INTEGER,"
                       " first_image TEXT, folder TEXT NOT NULL)"),
        QStringLiteral("CREATE UNIQUE INDEX IF NOT EXISTS records_key ON records(case_name, key) WHERE key IS NOT NULL"),
        QStringLiteral("CREATE INDEX IF NOT EXISTS records_updated ON records(updated)"),
        QStringLiteral("CREATE INDEX IF NOT EXISTS records_marked_by ON records(marked_by)"),
        QStringLiteral("CREATE TABLE IF NOT EXISTS links (from_id TEXT NOT NULL, rel TEXT, to_id TEXT, to_case TEXT, to_key TEXT, ref TEXT)"),
        QStringLiteral("CREATE INDEX IF NOT EXISTS links_from ON links(from_id)"),
        QStringLiteral("CREATE INDEX IF NOT EXISTS links_to ON links(to_id)"),
        QStringLiteral("CREATE INDEX IF NOT EXISTS links_to_key ON links(to_case, to_key)"),
        QStringLiteral("CREATE TABLE IF NOT EXISTS record_images (id TEXT NOT NULL, sha256 TEXT NOT NULL)"),
        QStringLiteral("CREATE INDEX IF NOT EXISTS record_images_id ON record_images(id)"),
        QStringLiteral("CREATE INDEX IF NOT EXISTS record_images_sha ON record_images(sha256)")};
    for (const QString &s : ddl) {
        if (!q.exec(s)) {
            if (error) *error = QStringLiteral("%1: %2").arg(dbPath, q.lastError().text());
            return false;
        }
    }
    if (fresh) check();
    return true;
}

// ---------------------------------------------------------------- images

QString TrainingStore::imageJsonPath(const QString &sha) const
{
    return QStringLiteral("%1/images/%2/%3.json").arg(m_settings.root, sha.left(2), sha);
}

QString TrainingStore::imagePath(const QString &sha, const QString &type) const
{
    return QStringLiteral("%1/images/%2/%3.%4").arg(m_settings.root, sha.left(2), sha, extOf(type));
}

bool TrainingStore::imageInfo(const QString &sha, QJsonObject *info) const
{
    return isSha256(sha) && readObj(imageJsonPath(sha), info);
}

bool TrainingStore::imageMarkedBy(const QString &sha, const QString &person) const
{
    if (!isSha256(sha) || person.isEmpty()) return false;
    QSqlQuery q(QSqlDatabase::database(m_conn));
    q.prepare(QStringLiteral("SELECT 1 FROM record_images i JOIN records r ON r.id = i.id WHERE i.sha256 = ? AND r.marked_by = ? LIMIT 1"));
    q.addBindValue(sha);
    q.addBindValue(person);
    return q.exec() && q.next();
}

Result TrainingStore::storeImageFile(const QString &tempPath, const QString &sha, const QString &by, QJsonObject *info)
{
    QImageReader reader(tempPath);
    reader.setDecideFormatFromContent(true);
    Kind kind;
    if (!reader.canRead() || !kindOf(reader.format(), &kind)) {
        QFile::remove(tempPath);
        return bad(QStringLiteral("not a PNG, JPEG, WebP or TIFF image"));
    }
    const QSize size = reader.size();
    if (!size.isValid() || size.isEmpty()) {
        QFile::remove(tempPath);
        return bad(QStringLiteral("the image's size cannot be read"));
    }
    if (qint64(size.width()) * size.height() > kMaxPixels) {
        QFile::remove(tempPath);
        return Result::fail(413, QStringLiteral("too_large"), QStringLiteral("%1 x %2 pixels: at most 400 Mpx").arg(size.width()).arg(size.height()));
    }
    const qint64 bytes = QFileInfo(tempPath).size();
    QDir().mkpath(QFileInfo(imageJsonPath(sha)).path());
    const QString dest = imagePath(sha, kind.type);
    QFile::remove(dest);
    if (!QFile::rename(tempPath, dest)) {
        QFile::remove(tempPath);
        return Result::fail(500, QStringLiteral("internal"), QStringLiteral("cannot store image %1").arg(sha));
    }
    const QJsonObject meta{{"sha256", sha}, {"type", kind.type}, {"width", size.width()}, {"height", size.height()},
                           {"bytes", bytes}, {"first_seen", isoNow()}, {"first_by", by}};
    QString e;
    if (!writeJsonAtomic(imageJsonPath(sha), meta, &e)) return Result::fail(500, QStringLiteral("internal"), e);
    *info = QJsonObject{{"sha256", sha}, {"type", kind.type}, {"width", size.width()}, {"height", size.height()}, {"bytes", bytes}, {"new", true}};
    return {};
}

Result TrainingStore::putImage(const QByteArray &bytes, const QString &by, QJsonObject *info)
{
    if (bytes.isEmpty()) return bad(QStringLiteral("no image bytes"));
    if (bytes.size() > m_settings.maxImageMb * 1024 * 1024)
        return Result::fail(413, QStringLiteral("too_large"), QStringLiteral("image larger than %1 MB").arg(m_settings.maxImageMb));
    const QString sha = sha256Hex(bytes);
    QJsonObject known;
    if (imageInfo(sha, &known)) {
        *info = QJsonObject{{"sha256", sha}, {"type", known.value("type")}, {"width", known.value("width")}, {"height", known.value("height")},
                            {"bytes", known.value("bytes")}, {"new", false}};
        return {};
    }
    const QString temp = QStringLiteral("%1/incoming/%2.%3.tmp").arg(m_settings.root, sha, QUuid::createUuid().toString(QUuid::Id128));
    if (!writeBytes(temp, bytes)) return Result::fail(500, QStringLiteral("internal"), QStringLiteral("cannot write %1").arg(temp));
    return storeImageFile(temp, sha, by, info);
}

Result TrainingStore::putChunk(const QJsonObject &body, const QString &by, QJsonObject *answer)
{
    const QString sha = body.value("sha256").toString();
    if (!isSha256(sha)) return bad(QStringLiteral("sha256: 64 lower-case hex digits"));
    QJsonObject known;
    if (imageInfo(sha, &known)) {
        *answer = QJsonObject{{"received", known.value("bytes")}, {"size", known.value("bytes")}, {"complete", true},
                              {"image", QJsonObject{{"sha256", sha}, {"type", known.value("type")}, {"width", known.value("width")},
                                                    {"height", known.value("height")}, {"bytes", known.value("bytes")}, {"new", false}}}};
        return {};
    }
    const QString part = QStringLiteral("%1/incoming/%2.part").arg(m_settings.root, sha);
    const QString partJson = QStringLiteral("%1/incoming/%2.json").arg(m_settings.root, sha);
    QJsonObject state;
    const bool started = readObj(partJson, &state);
    const qint64 received = started ? QFileInfo(part).size() : 0;
    if (!body.contains("b64")) {
        *answer = QJsonObject{{"received", received}, {"size", started ? state.value("size") : QJsonValue()}, {"complete", false}};
        return {};
    }
    const qint64 size = body.value("size").toInteger(-1);
    const qint64 offset = body.value("offset").toInteger(-1);
    if (size <= 0 || size > m_settings.maxImageMb * 1024 * 1024)
        return Result::fail(413, QStringLiteral("too_large"), QStringLiteral("size: 1 byte to %1 MB").arg(m_settings.maxImageMb));
    if (started && state.value("size").toInteger() != size)
        return Result::fail(409, QStringLiteral("conflict"), QStringLiteral("this upload was started with size %1").arg(state.value("size").toInteger()),
                            {{"received", received}, {"size", state.value("size")}});
    const QByteArray chunk = QByteArray::fromBase64(body.value("b64").toString().toLatin1(), QByteArray::AbortOnBase64DecodingErrors);
    if (chunk.isEmpty() && !body.value("b64").toString().isEmpty()) return bad(QStringLiteral("b64: not base64"));
    if (chunk.size() > kMaxChunk) return Result::fail(413, QStringLiteral("too_large"), QStringLiteral("a chunk is at most 192 KiB decoded"));
    if (offset < 0 || offset > received)
        return Result::fail(409, QStringLiteral("conflict"), QStringLiteral("offset %1: %2 bytes received so far").arg(offset).arg(received),
                            {{"received", received}, {"size", size}});
    if (offset + chunk.size() > size) return bad(QStringLiteral("the chunk runs past size"));
    if (!started) {
        QString e;
        if (!writeJsonAtomic(partJson, {{"size", size}, {"type", body.value("type").toString()}, {"started", isoNow()}, {"by", by}}, &e))
            return Result::fail(500, QStringLiteral("internal"), e);
    }
    QFile f(part);
    if (!f.open(QIODevice::ReadWrite) || !f.seek(offset) || f.write(chunk) != chunk.size())
        return Result::fail(500, QStringLiteral("internal"), QStringLiteral("cannot write %1").arg(part));
    f.close();
    const qint64 now = QFileInfo(part).size();
    if (now < size) {
        *answer = QJsonObject{{"received", now}, {"size", size}, {"complete", false}};
        return {};
    }
    // Complete: the bytes must be the image named.
    QFile whole(part);
    QCryptographicHash h(QCryptographicHash::Sha256);
    if (!whole.open(QIODevice::ReadOnly) || !h.addData(&whole)) return Result::fail(500, QStringLiteral("internal"), QStringLiteral("cannot read %1").arg(part));
    whole.close();
    if (QString::fromLatin1(h.result().toHex()) != sha) {
        QFile::remove(part);
        QFile::remove(partJson);
        return bad(QStringLiteral("the bytes received do not have SHA-256 %1: the upload is discarded, start again").arg(sha));
    }
    QJsonObject info;
    const Result r = storeImageFile(part, sha, by, &info);
    QFile::remove(partJson);
    QFile::remove(part);
    if (!r.ok()) return r;
    *answer = QJsonObject{{"received", size}, {"size", size}, {"complete", true}, {"image", info}};
    return {};
}

Result TrainingStore::readImage(const QString &sha, int max, QByteArray *bytes, QString *contentType)
{
    QJsonObject info;
    if (!imageInfo(sha, &info)) return notFound(QStringLiteral("no image %1").arg(sha));
    const QString path = imagePath(sha, info.value("type").toString());
    if (max == 0) {
        QFile f(path);
        if (!f.open(QIODevice::ReadOnly)) return notFound(QStringLiteral("image %1 is missing").arg(sha));
        *bytes = f.readAll();
        *contentType = info.value("type").toString();
        return {};
    }
    if (max != 256 && max != 512 && max != 1024 && max != 2048) return bad(QStringLiteral("max: 256, 512, 1024 or 2048"));
    const QString preview = QStringLiteral("%1/previews/%2/%3-%4.jpg").arg(m_settings.root, sha.left(2), sha).arg(max);
    QFile cached(preview);
    if (cached.open(QIODevice::ReadOnly)) {
        *bytes = cached.readAll();
        *contentType = QStringLiteral("image/jpeg");
        return {};
    }
    QImageReader::setAllocationLimit(2048);
    QImageReader reader(path);
    reader.setDecideFormatFromContent(true);
    const QSize full = reader.size();
    // JPEG can decode straight at the smaller size.
    if (full.isValid() && info.value("type").toString() == QLatin1String("image/jpeg") && std::max(full.width(), full.height()) > max)
        reader.setScaledSize(full.scaled(max, max, Qt::KeepAspectRatio));
    QImage img = reader.read();
    if (img.isNull()) return Result::fail(500, QStringLiteral("internal"), QStringLiteral("image %1 cannot be decoded: %2").arg(sha, reader.errorString()));
    if (img.format() == QImage::Format_Grayscale16) img = stretch16(img);
    else if (img.format() != QImage::Format_Grayscale8) img = img.convertToFormat(QImage::Format_RGB32);
    if (std::max(img.width(), img.height()) > max) img = img.scaled(max, max, Qt::KeepAspectRatio, Qt::SmoothTransformation);
    QByteArray out;
    QBuffer buf(&out);
    buf.open(QIODevice::WriteOnly);
    if (!img.save(&buf, "JPEG", 85)) return Result::fail(500, QStringLiteral("internal"), QStringLiteral("cannot make a JPEG of %1").arg(sha));
    QDir().mkpath(QFileInfo(preview).path());
    writeBytes(preview, out);
    *bytes = out;
    *contentType = QStringLiteral("image/jpeg");
    return {};
}

// ---------------------------------------------------------------- records: checks

Result TrainingStore::normalizeImage(const QJsonObject &in, QJsonObject *out) const
{
    for (auto it = in.begin(); it != in.end(); ++it)
        if (it.key() != QLatin1String("sha256") && it.key() != QLatin1String("role") && it.key() != QLatin1String("name")
            && it.key() != QLatin1String("time") && it.key() != QLatin1String("meta") && it.key() != QLatin1String("index"))
            return bad(QStringLiteral("image: unknown field \"%1\"").arg(it.key()));
    const QString sha = in.value("sha256").toString();
    QJsonObject info;
    if (!imageInfo(sha, &info)) return bad(QStringLiteral("image %1 is not in the store: upload it first").arg(sha.isEmpty() ? QStringLiteral("(no sha256)") : sha));
    QJsonObject o{{"sha256", sha}, {"type", info.value("type")}, {"width", info.value("width")}, {"height", info.value("height")},
                  {"bytes", info.value("bytes")}};
    for (const char *k : {"role", "name", "time"}) {
        const QJsonValue v = in.value(QLatin1String(k));
        if (v.isNull() || v.isUndefined()) continue;
        if (!v.isString() || v.toString().size() > 256 || !noControl(v.toString())) return bad(QStringLiteral("image %1: text of at most 256 characters").arg(QLatin1String(k)));
        o.insert(QLatin1String(k), v);
    }
    if (in.contains("meta")) {
        if (!in.value("meta").isObject()) return bad(QStringLiteral("image meta: a JSON object"));
        if (compact(in.value("meta")).size() > kMaxImageMeta) return bad(QStringLiteral("image meta: at most 16 KiB"));
        o.insert("meta", in.value("meta"));
    }
    *out = o;
    return {};
}

Result TrainingStore::normalizeFields(const QJsonObject &caseDef, const QJsonObject &in, bool review, QJsonObject *out) const
{
    QJsonObject o;
    for (auto it = in.begin(); it != in.end(); ++it) {
        const QString f = it.key();
        const QJsonValue v = it.value();
        if (!kFields.contains(f)) continue; // op, case, key and the like are checked by the caller
        if (f == QLatin1String("complete")) {
            if (review) return bad(QStringLiteral("complete: not changed by a reviewer"));
            if (!v.isBool()) return bad(QStringLiteral("complete: true or false"));
        } else if (f == QLatin1String("subject")) {
            if (!v.isObject()) return bad(QStringLiteral("subject: a JSON object"));
            const QJsonObject s = v.toObject();
            if (s.size() > 32) return bad(QStringLiteral("subject: at most 32 keys"));
            for (auto s2 = s.begin(); s2 != s.end(); ++s2) {
                if (!subjectKey(s2.key())) return bad(QStringLiteral("subject key \"%1\": letters, digits, . _ -, at most 64").arg(s2.key()));
                const QJsonValue x = s2.value();
                if (x.isObject() || x.isArray()) return bad(QStringLiteral("subject %1: a string, number, boolean or null").arg(s2.key()));
                if (x.isString() && (x.toString().size() > 1024 || !noControl(x.toString()))) return bad(QStringLiteral("subject %1: at most 1024 characters").arg(s2.key()));
            }
        } else if (f == QLatin1String("time")) {
            if (!v.isNull() && (!v.isString() || !fromIso(v.toString()).isValid())) return bad(QStringLiteral("time: ISO 8601 or null"));
        } else if (f == QLatin1String("images")) {
            if (!v.isArray()) return bad(QStringLiteral("images: a list"));
            if (v.toArray().size() > kMaxImages) return bad(QStringLiteral("images: at most %1").arg(kMaxImages));
            QJsonArray imgs;
            for (const auto &x : v.toArray()) {
                QJsonObject n;
                if (Result r = normalizeImage(x.toObject(), &n); !r.ok()) return r;
                imgs.append(n);
            }
            o.insert(f, imgs);
            continue;
        } else if (f == QLatin1String("marks")) {
            if (!v.isArray()) return bad(QStringLiteral("marks: a list"));
            if (v.toArray().size() > kMaxMarks) return bad(QStringLiteral("marks: at most %1").arg(kMaxMarks));
        } else if (f == QLatin1String("score")) {
            const QJsonArray range = caseDef.value("score").toArray();
            if (!v.isNull()) {
                if (range.isEmpty()) return bad(QStringLiteral("score: case %1 has no score").arg(caseDef.value("name").toString()));
                const double d = v.toDouble(-1e18);
                if (!v.isDouble() || d != std::floor(d) || d < range.at(0).toInt() || d > range.at(1).toInt())
                    return bad(QStringLiteral("score: a whole number from %1 to %2").arg(range.at(0).toInt()).arg(range.at(1).toInt()));
                o.insert(f, int(d));
                continue;
            }
        } else if (f == QLatin1String("score_label")) {
            if (!v.isNull() && (!v.isString() || v.toString().size() > 128 || !noControl(v.toString()))) return bad(QStringLiteral("score_label: at most 128 characters"));
        } else if (f == QLatin1String("class")) {
            const QStringList classes = strings(caseDef.value("classes"));
            if (!v.isNull() && !classes.contains(v.toString()))
                return bad(classes.isEmpty() ? QStringLiteral("class: case %1 has no classes").arg(caseDef.value("name").toString())
                                             : QStringLiteral("class: one of %1").arg(classes.join(QStringLiteral(", "))));
        } else if (f == QLatin1String("data")) {
            if (!v.isObject()) return bad(QStringLiteral("data: a JSON object"));
            if (compact(v).size() > kMaxData) return bad(QStringLiteral("data: at most 1 MiB"));
        } else if (f == QLatin1String("links")) {
            if (!v.isArray()) return bad(QStringLiteral("links: a list"));
            if (v.toArray().size() > kMaxLinks) return bad(QStringLiteral("links: at most %1").arg(kMaxLinks));
            const QJsonObject rels = caseDef.value("links").toObject();
            QJsonArray links;
            for (const auto &x : v.toArray()) {
                const QJsonObject l = x.toObject();
                const QString rel = l.value("rel").toString();
                if (!rels.contains(rel))
                    return bad(QStringLiteral("link rel \"%1\": case %2 allows %3").arg(rel, caseDef.value("name").toString(),
                                                                                       rels.isEmpty() ? QStringLiteral("none") : QStringList(rels.keys()).join(QStringLiteral(", "))));
                const QStringList targets = strings(rels.value(rel));
                QJsonObject n{{"rel", rel}};
                if (l.contains("ref")) {
                    if (!targets.contains(QStringLiteral("outside"))) return bad(QStringLiteral("link %1: not to an outside object").arg(rel));
                    const QJsonObject ref = l.value("ref").toObject();
                    if (ref.isEmpty() || ref.size() > 8) return bad(QStringLiteral("link %1: ref is a JSON object of 1 to 8 keys").arg(rel));
                    for (auto r = ref.begin(); r != ref.end(); ++r)
                        if (r.value().isObject() || r.value().isArray()) return bad(QStringLiteral("link %1: ref values are plain").arg(rel));
                    n.insert("ref", ref);
                } else if (l.contains("to")) {
                    const QString to = l.value("to").toString();
                    QJsonObject target;
                    QString folder;
                    if (!load(to, &target, &folder).ok()) return bad(QStringLiteral("link %1: no record %2").arg(rel, to));
                    if (!targets.contains(target.value("case").toString())) return bad(QStringLiteral("link %1: to a %2 record").arg(rel, targets.join(QStringLiteral(" or "))));
                    n.insert("to", to);
                } else {
                    const QString tc = l.value("case").toString(), tk = l.value("key").toString();
                    if (!targets.contains(tc)) return bad(QStringLiteral("link %1: case must be %2").arg(rel, targets.join(QStringLiteral(" or "))));
                    if (tk.isEmpty() || tk.size() > 256) return bad(QStringLiteral("link %1: key of 1 to 256 characters").arg(rel));
                    n.insert("case", tc);
                    n.insert("key", tk);
                }
                links.append(n);
            }
            o.insert(f, links);
            continue;
        }
        o.insert(f, v);
    }
    *out = o;
    return {};
}

// The whole record's rules: required subject keys, marks against the images, the least images when complete.
Result TrainingStore::checkRecord(const QJsonObject &caseDef, const QJsonObject &rec, bool completing) const
{
    const QJsonObject subject = rec.value("subject").toObject();
    for (const QString &k : strings(caseDef.value("subject_required")))
        if (subject.value(k).isNull() || subject.value(k).isUndefined() || subject.value(k).toString() == QLatin1String(""))
            if (!subject.value(k).isDouble() && !subject.value(k).isBool())
                return bad(QStringLiteral("subject.%1 is required for case %2").arg(k, caseDef.value("name").toString()));
    const QJsonArray images = rec.value("images").toArray();
    if ((completing || rec.value("complete").toBool()) && images.size() < caseDef.value("images_min").toInt())
        return bad(QStringLiteral("case %1 needs at least %2 image(s)").arg(caseDef.value("name").toString()).arg(caseDef.value("images_min").toInt()));
    const QStringList labels = strings(caseDef.value("labels"));
    const QJsonArray range = caseDef.value("score").toArray();
    const double eps = 1e-9;
    int i = 0;
    for (const auto &mv : rec.value("marks").toArray()) {
        const QJsonObject m = mv.toObject();
        const QString where = QStringLiteral("mark %1").arg(i++);
        for (auto it = m.begin(); it != m.end(); ++it) {
            static const QStringList known{"image", "kind", "x", "y", "w", "h", "points", "units", "label", "number", "score", "note", "data"};
            if (!known.contains(it.key())) return bad(QStringLiteral("%1: unknown field \"%2\"").arg(where, it.key()));
        }
        const int img = m.value("image").toInt(-1);
        if (!m.value("image").isDouble() || img < 0 || img >= images.size()) return bad(QStringLiteral("%1: image is an index into images (%2)").arg(where).arg(images.size()));
        const QString units = m.value("units").toString(QStringLiteral("fraction"));
        double W = 1, H = 1;
        if (units == QLatin1String("px")) {
            W = images.at(img).toObject().value("width").toDouble();
            H = images.at(img).toObject().value("height").toDouble();
        } else if (units != QLatin1String("fraction")) {
            return bad(QStringLiteral("%1: units fraction or px").arg(where));
        }
        auto inX = [&](const QJsonValue &v) { return v.isDouble() && v.toDouble() >= -eps && v.toDouble() <= W + eps; };
        auto inY = [&](const QJsonValue &v) { return v.isDouble() && v.toDouble() >= -eps && v.toDouble() <= H + eps; };
        const QString kind = m.value("kind").toString();
        if (kind == QLatin1String("point")) {
            if (!inX(m.value("x")) || !inY(m.value("y"))) return bad(QStringLiteral("%1: x, y within the image").arg(where));
        } else if (kind == QLatin1String("box")) {
            if (!inX(m.value("x")) || !inY(m.value("y")) || !m.value("w").isDouble() || !m.value("h").isDouble()
                || m.value("w").toDouble() < 0 || m.value("h").toDouble() < 0
                || m.value("x").toDouble() + m.value("w").toDouble() > W + eps || m.value("y").toDouble() + m.value("h").toDouble() > H + eps)
                return bad(QStringLiteral("%1: a box x, y (top-left), w, h within the image").arg(where));
        } else if (kind == QLatin1String("polygon")) {
            const QJsonArray pts = m.value("points").toArray();
            if (pts.size() < 3 || pts.size() > 10000) return bad(QStringLiteral("%1: a polygon of 3 to 10000 points").arg(where));
            for (const auto &p : pts)
                if (p.toArray().size() != 2 || !inX(p.toArray().at(0)) || !inY(p.toArray().at(1)))
                    return bad(QStringLiteral("%1: polygon points [x, y] within the image").arg(where));
        } else {
            return bad(QStringLiteral("%1: kind point, box or polygon").arg(where));
        }
        if (m.contains("label")) {
            const QString l = m.value("label").toString();
            if (labels.isEmpty() ? !plainName(l) : !labels.contains(l))
                return bad(labels.isEmpty() ? QStringLiteral("%1: label of a-z, 0-9, _ (at most 32)").arg(where)
                                            : QStringLiteral("%1: label one of %2").arg(where, labels.join(QStringLiteral(", "))));
        }
        if (m.contains("number")) {
            const double n = m.value("number").toDouble(-1);
            if (!m.value("number").isDouble() || n != std::floor(n) || n < 0 || n > 100000) return bad(QStringLiteral("%1: number 0 to 100000").arg(where));
        }
        if (m.contains("score")) {
            const double s = m.value("score").toDouble(-1e18);
            if (range.isEmpty() || !m.value("score").isDouble() || s != std::floor(s) || s < range.at(0).toInt() || s > range.at(1).toInt())
                return bad(QStringLiteral("%1: score in the case's range").arg(where));
        }
        if (m.contains("note") && (!m.value("note").isString() || m.value("note").toString().size() > 1000)) return bad(QStringLiteral("%1: note of at most 1000 characters").arg(where));
        if (m.contains("data") && (!m.value("data").isObject() || compact(m.value("data")).size() > kMaxMarkData)) return bad(QStringLiteral("%1: data a JSON object of at most 16 KiB").arg(where));
    }
    return {};
}

bool TrainingStore::sameWriter(const QJsonObject &rec, const TrainingActor &a) const
{
    const QJsonObject s = rec.value("source").toObject();
    if (!a.instrument.isEmpty()) return s.value("instrument").toString() == a.instrument;
    if (!a.app.isEmpty()) return s.value("app").toString() == a.app && s.value("instrument").toString().isEmpty();
    if (!a.client.isEmpty()) return s.value("client").toString() == a.client && s.value("app").toString().isEmpty();
    return false;
}

Result TrainingStore::prepare(const QJsonObject &w, const TrainingActor &a, Prepared *p) const
{
    p->op = w.value("op").toString(QStringLiteral("create"));
    if (p->op != QLatin1String("create") && p->op != QLatin1String("upsert") && p->op != QLatin1String("update"))
        return bad(QStringLiteral("op: create, upsert or update"));
    p->caseName = w.value("case").toString();
    p->caseDef = trainingCase(p->caseName);
    if (p->caseDef.isEmpty()) return bad(QStringLiteral("case \"%1\" is not a case of the training store").arg(p->caseName));
    const QJsonValue key = w.value("key");
    if (!key.isUndefined() && !key.isNull()) {
        if (!key.isString() || key.toString().isEmpty() || key.toString().size() > 256 || !noControl(key.toString()))
            return bad(QStringLiteral("key: 1 to 256 characters"));
        p->key = key.toString();
    }
    if (p->key.isEmpty() && p->op != QLatin1String("create")) return bad(QStringLiteral("op %1 needs a key").arg(p->op));
    for (auto it = w.begin(); it != w.end(); ++it)
        if (!kFields.contains(it.key()) && it.key() != QLatin1String("op") && it.key() != QLatin1String("case") && it.key() != QLatin1String("key"))
            return bad(QStringLiteral("unknown field \"%1\"").arg(it.key()));
    QJsonObject fields;
    if (Result r = normalizeFields(p->caseDef, w, false, &fields); !r.ok()) return r;

    if (!p->key.isEmpty()) {
        QString id;
        if (findKey(p->caseName, p->key, &id).ok()) {
            p->exists = true;
            p->id = id;
            if (Result r = load(id, &p->rec, &p->folder); !r.ok()) return r;
        }
    }
    if (p->exists && p->op == QLatin1String("create")) return Result::fail(409, QStringLiteral("key_exists"), QStringLiteral("case %1 already has key %2").arg(p->caseName, p->key), {{"id", p->id}});
    if (!p->exists && p->op == QLatin1String("update")) {
        p->skip = true;
        return {};
    }
    const QString now = isoNow();
    if (!p->exists) {
        p->id = QUuid::createUuidV7().toString(QUuid::WithoutBraces);
        p->folder = QStringLiteral("records/%1/%2/%3").arg(p->caseName, QDateTime::currentDateTimeUtc().toString(QStringLiteral("yyyy-MM")), p->id);
        QJsonObject sent;
        for (auto it = fields.begin(); it != fields.end(); ++it) sent.insert(it.key(), hashValue(it.value()));
        QJsonObject rec{{"format", kFormat}, {"id", p->id}, {"case", p->caseName}, {"key", p->key.isEmpty() ? QJsonValue() : QJsonValue(p->key)},
                        {"revision", 1}, {"complete", true},
                        {"source", QJsonObject{{"app", a.app.isEmpty() ? QJsonValue() : QJsonValue(a.app)}, {"via", a.via},
                                               {"instrument", a.instrument.isEmpty() ? QJsonValue() : QJsonValue(a.instrument)},
                                               {"client", a.client.isEmpty() ? QJsonValue() : QJsonValue(a.client)}}},
                        {"marked_by", a.person.isEmpty() ? QJsonValue() : QJsonValue(a.person)}, {"time", QJsonValue()},
                        {"created", now}, {"updated", now}, {"updated_by", a.person.isEmpty() ? QJsonValue() : QJsonValue(a.person)},
                        {"subject", QJsonObject()}, {"images", QJsonArray()}, {"marks", QJsonArray()}, {"score", QJsonValue()},
                        {"score_label", QJsonValue()}, {"class", QJsonValue()}, {"data", QJsonObject()}, {"event_count", 0},
                        {"links", QJsonArray()},
                        {"validation", QJsonObject{{"status", "unchecked"}, {"by", QJsonValue()}, {"at", QJsonValue()}, {"note", QJsonValue()}}},
                        {"writer_sent", sent}};
        for (auto it = fields.begin(); it != fields.end(); ++it) rec.insert(it.key(), it.value());
        p->rec = rec;
        p->changed = fields.keys();
        if (Result r = checkRecord(p->caseDef, p->rec, false); !r.ok()) return r;
        return {};
    }
    // An update: only what this writer sends differently from last time (§4.1).
    if (!sameWriter(p->rec, a))
        return Result::fail(403, QStringLiteral("forbidden"), QStringLiteral("record %1 was written by another source").arg(p->id));
    QJsonObject sent = p->rec.value("writer_sent").toObject();
    QJsonObject rec = p->rec;
    for (auto it = fields.begin(); it != fields.end(); ++it) {
        const QString h = hashValue(it.value());
        if (sent.value(it.key()).toString() == h) continue;
        sent.insert(it.key(), h);
        p->sentChanged = true;
        if (it.key() == QLatin1String("complete")) {
            if (!it.value().toBool() && rec.value("complete").toBool())
                return Result::fail(409, QStringLiteral("complete"), QStringLiteral("record %1 is complete: it cannot be opened again").arg(p->id));
        }
        if (rec.value(it.key()) == it.value()) continue;
        rec.insert(it.key(), it.value());
        p->changed << it.key();
    }
    rec.insert("writer_sent", sent);
    if (!p->changed.isEmpty()) {
        const bool completing = p->changed.contains(QStringLiteral("complete"));
        if (Result r = checkRecord(p->caseDef, rec, completing); !r.ok()) return r;
        rec.insert("revision", rec.value("revision").toInt() + 1);
        rec.insert("updated", now);
        rec.insert("updated_by", a.person.isEmpty() ? QJsonValue() : QJsonValue(a.person));
        p->previousStatus = rec.value("validation").toObject().value("status").toString();
        bool reviewed = false;
        for (const QString &f : p->changed) reviewed = reviewed || kReviewed.contains(f);
        if (reviewed && (p->previousStatus != QLatin1String("unchecked") || !rec.value("validation").toObject().value("images").toArray().isEmpty()))
            rec.insert("validation", QJsonObject{{"status", "unchecked"}, {"by", QJsonValue()}, {"at", QJsonValue()}, {"note", QJsonValue()}});
    }
    p->rec = rec;
    return {};
}

Result TrainingStore::checkWrite(const QJsonObject &w, const TrainingActor &a) const
{
    Prepared p;
    return prepare(w, a, &p);
}

Result TrainingStore::write(const QJsonObject &w, const TrainingActor &a, QJsonObject *answer)
{
    Prepared p;
    if (Result r = prepare(w, a, &p); !r.ok()) return r;
    QJsonObject shown = p.rec; // what the writer sent last time stays inside record.json
    shown.remove(QStringLiteral("writer_sent"));
    if (p.skip) {
        *answer = QJsonObject{{"result", "skipped"}, {"reason", "not_found"}, {"key", p.key}};
        return {};
    }
    QString e;
    if (!p.exists) {
        const QJsonObject line{{"revision", 1}, {"at", p.rec.value("created")}, {"by", p.rec.value("marked_by")}, {"via", a.via},
                               {"op", "create"}, {"fields", QJsonArray::fromStringList(p.changed)}};
        if (!save(p.rec, p.folder, line, true, &e)) return Result::fail(500, QStringLiteral("internal"), e);
        *answer = QJsonObject{{"result", "created"}, {"id", p.id}, {"key", p.key}, {"record", shown}};
        return {};
    }
    if (p.changed.isEmpty()) {
        // Only what the writer sent changed (the reviewer's version stays): no revision.
        if (p.sentChanged && !save(p.rec, p.folder, {}, false, &e)) return Result::fail(500, QStringLiteral("internal"), e);
        *answer = QJsonObject{{"result", "unchanged"}, {"id", p.id}, {"key", p.key}, {"record", shown}};
        return {};
    }
    QJsonObject line{{"revision", p.rec.value("revision")}, {"at", p.rec.value("updated")}, {"by", p.rec.value("updated_by")}, {"via", a.via},
                     {"op", "update"}, {"fields", QJsonArray::fromStringList(p.changed)}};
    if (p.rec.value("validation").toObject().value("status").toString() != p.previousStatus)
        line.insert("status", QJsonObject{{"from", p.previousStatus}, {"to", "unchecked"}});
    if (!save(p.rec, p.folder, line, true, &e)) return Result::fail(500, QStringLiteral("internal"), e);
    *answer = QJsonObject{{"result", "updated"}, {"id", p.id}, {"key", p.key}, {"record", shown}};
    return {};
}

// ---------------------------------------------------------------- records: files and index

Result TrainingStore::load(const QString &id, QJsonObject *rec, QString *folder) const
{
    if (!isId(id)) return notFound(QStringLiteral("no record %1").arg(id));
    QSqlQuery q(QSqlDatabase::database(m_conn));
    q.prepare(QStringLiteral("SELECT folder FROM records WHERE id = ?"));
    q.addBindValue(id);
    if (!q.exec() || !q.next()) return notFound(QStringLiteral("no record %1").arg(id));
    *folder = q.value(0).toString();
    if (!readObj(m_settings.root + QLatin1Char('/') + *folder + QStringLiteral("/record.json"), rec))
        return Result::fail(500, QStringLiteral("internal"), QStringLiteral("record %1: record.json cannot be read (run the check)").arg(id));
    return {};
}

Result TrainingStore::get(const QString &id, QJsonObject *record) const
{
    QString folder;
    if (Result r = load(id, record, &folder); !r.ok()) return r;
    record->remove(QStringLiteral("writer_sent"));
    return {};
}

Result TrainingStore::findKey(const QString &caseName, const QString &key, QString *id) const
{
    QSqlQuery q(QSqlDatabase::database(m_conn));
    q.prepare(QStringLiteral("SELECT id FROM records WHERE case_name = ? AND key = ?"));
    q.addBindValue(caseName);
    q.addBindValue(key);
    if (!q.exec() || !q.next()) return notFound(QStringLiteral("no %1 record with key %2").arg(caseName, key));
    *id = q.value(0).toString();
    return {};
}

bool TrainingStore::save(const QJsonObject &rec, const QString &folder, const QJsonObject &historyLine, bool snapshot, QString *error)
{
    const QString dir = m_settings.root + QLatin1Char('/') + folder;
    if (!QDir().mkpath(dir + QStringLiteral("/revisions"))) {
        if (error) *error = QStringLiteral("cannot make %1").arg(dir);
        return false;
    }
    // record.json first: it is the truth (§2.3).
    if (!writeJsonAtomic(dir + QStringLiteral("/record.json"), rec, error)) return false;
    if (snapshot) {
        QJsonObject copy = rec;
        copy.remove(QStringLiteral("writer_sent"));
        if (!writeJsonAtomic(QStringLiteral("%1/revisions/%2.json").arg(dir).arg(rec.value("revision").toInt()), copy, error)) return false;
    }
    if (!historyLine.isEmpty() && !appendJsonLine(dir + QStringLiteral("/history.jsonl"), historyLine, error)) return false;
    return index(rec, folder, error);
}

bool TrainingStore::index(const QJsonObject &rec, const QString &folder, QString *error)
{
    QSqlDatabase db = QSqlDatabase::database(m_conn);
    const QString id = rec.value("id").toString();
    db.transaction();
    QSqlQuery q(db);
    auto run = [&](const QString &sql, const QVariantList &values) {
        q.prepare(sql);
        for (const QVariant &v : values) q.addBindValue(v);
        if (q.exec()) return true;
        if (error) *error = QStringLiteral("training index: %1").arg(q.lastError().text());
        return false;
    };
    auto text = [](const QJsonValue &v) { return v.isNull() || v.isUndefined() ? QVariant() : QVariant(v.toString()); };
    const QJsonObject src = rec.value("source").toObject();
    const QJsonArray images = rec.value("images").toArray();
    const bool ok = run(QStringLiteral("DELETE FROM records WHERE id = ?"), {id})
        && run(QStringLiteral("DELETE FROM links WHERE from_id = ?"), {id})
        && run(QStringLiteral("DELETE FROM record_images WHERE id = ?"), {id})
        && run(QStringLiteral("INSERT INTO records (id, case_name, key, revision, complete, app, via, instrument, client, marked_by, status, time,"
                              " created, updated, subject, score, class, image_count, mark_count, event_count, first_image, folder)"
                              " VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?)"),
               {id, rec.value("case").toString(), text(rec.value("key")), rec.value("revision").toInt(), rec.value("complete").toBool() ? 1 : 0,
                text(src.value("app")), text(src.value("via")), text(src.value("instrument")), text(src.value("client")), text(rec.value("marked_by")),
                rec.value("validation").toObject().value("status").toString(), text(rec.value("time")), rec.value("created").toString(),
                rec.value("updated").toString(), QString::fromUtf8(compact(rec.value("subject"))),
                rec.value("score").isNull() ? QVariant() : QVariant(rec.value("score").toInt()), text(rec.value("class")),
                int(images.size()), int(rec.value("marks").toArray().size()), rec.value("event_count").toInt(),
                images.isEmpty() ? QVariant() : QVariant(images.first().toObject().value("sha256").toString()), folder});
    bool all = ok;
    for (const auto &lv : rec.value("links").toArray()) {
        if (!all) break;
        const QJsonObject l = lv.toObject();
        all = run(QStringLiteral("INSERT INTO links (from_id, rel, to_id, to_case, to_key, ref) VALUES (?, ?, ?, ?, ?, ?)"),
                  {id, l.value("rel").toString(), text(l.value("to")), text(l.value("case")), text(l.value("key")),
                   l.contains("ref") ? QVariant(QString::fromUtf8(compact(l.value("ref")))) : QVariant()});
    }
    QSet<QString> shas;
    for (const auto &iv : images) shas.insert(iv.toObject().value("sha256").toString());
    for (const QString &s : std::as_const(shas)) {
        if (!all) break;
        all = run(QStringLiteral("INSERT INTO record_images (id, sha256) VALUES (?, ?)"), {id, s});
    }
    if (!all) {
        db.rollback();
        return false;
    }
    return db.commit();
}

QStringList TrainingStore::readLines(const QString &path) const
{
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) return {};
    QStringList out;
    for (const QByteArray &l : f.readAll().split('\n'))
        if (!l.trimmed().isEmpty()) out << QString::fromUtf8(l);
    return out;
}

// ---------------------------------------------------------------- reading

Result TrainingStore::list(const QUrlQuery &q, const QString &onlyMarkedBy, QJsonObject *answer) const
{
    QStringList where;
    QVariantList values;
    auto eq = [&](const char *param, const char *column) {
        const QString v = q.queryItemValue(QLatin1String(param), QUrl::FullyDecoded);
        if (v.isEmpty()) return;
        where << QStringLiteral("%1 = ?").arg(QLatin1String(column));
        values << v;
    };
    eq("case", "case_name");
    eq("key", "key");
    eq("status", "status");
    eq("app", "app");
    eq("instrument", "instrument");
    eq("class", "class");
    eq("marked_by", "marked_by");
    if (!onlyMarkedBy.isEmpty()) {
        where << QStringLiteral("marked_by = ?");
        values << onlyMarkedBy;
    }
    const QString complete = q.queryItemValue(QStringLiteral("complete"));
    if (complete == QLatin1String("true") || complete == QLatin1String("false")) {
        where << QStringLiteral("complete = ?");
        values << (complete == QLatin1String("true") ? 1 : 0);
    } else if (!complete.isEmpty()) {
        return bad(QStringLiteral("complete: true or false"));
    }
    for (const char *p : {"since", "until"}) {
        const QString v = q.queryItemValue(QLatin1String(p), QUrl::FullyDecoded);
        if (v.isEmpty()) continue;
        const QDateTime t = fromIso(v);
        if (!t.isValid()) return bad(QStringLiteral("%1: ISO 8601").arg(QLatin1String(p)));
        where << (qstrcmp(p, "since") == 0 ? QStringLiteral("updated >= ?") : QStringLiteral("updated <= ?"));
        values << toIso(t);
    }
    for (const auto &item : q.queryItems(QUrl::FullyDecoded)) {
        if (!item.first.startsWith(QLatin1String("subject."))) continue;
        const QString k = item.first.mid(8);
        if (!subjectKey(k)) return bad(QStringLiteral("subject key \"%1\"").arg(k));
        where << QStringLiteral("CAST(json_extract(subject, ?) AS TEXT) = ?");
        values << QStringLiteral("$.\"%1\"").arg(k) << item.second;
    }
    const QString linkedTo = q.queryItemValue(QStringLiteral("linked_to"), QUrl::FullyDecoded);
    if (!linkedTo.isEmpty()) {
        QJsonObject target;
        QString folder;
        if (Result r = load(linkedTo, &target, &folder); !r.ok()) return r;
        QString sub = QStringLiteral("id IN (SELECT from_id FROM links WHERE (to_id = ? OR (to_case = ? AND to_key = ?))");
        values << linkedTo << target.value("case").toString() << target.value("key").toString();
        const QString rel = q.queryItemValue(QStringLiteral("rel"), QUrl::FullyDecoded);
        if (!rel.isEmpty()) {
            sub += QStringLiteral(" AND rel = ?");
            values << rel;
        }
        where << sub + QLatin1Char(')');
    }
    const QString after = q.queryItemValue(QStringLiteral("after"), QUrl::FullyDecoded);
    if (!after.isEmpty()) {
        where << QStringLiteral("id < ?");
        values << after;
    }
    int limit = 100;
    if (q.hasQueryItem(QStringLiteral("limit"))) {
        bool ok = false;
        limit = q.queryItemValue(QStringLiteral("limit")).toInt(&ok);
        if (!ok || limit < 1 || limit > 500) return bad(QStringLiteral("limit: 1 to 500"));
    }
    const QString fullParam = q.queryItemValue(QStringLiteral("full"));
    const bool full = fullParam == QLatin1String("true") || fullParam == QLatin1String("1");
    QSqlQuery s(QSqlDatabase::database(m_conn));
    s.prepare(QStringLiteral("SELECT id, case_name, key, revision, complete, app, via, instrument, client, marked_by, status, time, created,"
                             " updated, subject, score, class, image_count, mark_count, event_count, first_image, folder FROM records%1 ORDER BY id DESC LIMIT %2")
                  .arg(where.isEmpty() ? QString() : QStringLiteral(" WHERE ") + where.join(QStringLiteral(" AND ")))
                  .arg(limit + 1));
    for (const QVariant &v : values) s.addBindValue(v);
    if (!s.exec()) return Result::fail(500, QStringLiteral("internal"), QStringLiteral("training index: %1").arg(s.lastError().text()));
    QJsonArray out;
    QString next;
    auto val = [](const QVariant &v) { return v.isNull() ? QJsonValue() : QJsonValue::fromVariant(v); };
    while (s.next()) {
        if (out.size() == limit) {
            next = out.last().toObject().value("id").toString();
            break;
        }
        if (full) {
            QJsonObject rec;
            if (!readObj(m_settings.root + QLatin1Char('/') + s.value(21).toString() + QStringLiteral("/record.json"), &rec)) continue;
            rec.remove(QStringLiteral("writer_sent"));
            out.append(rec);
            continue;
        }
        out.append(QJsonObject{{"id", s.value(0).toString()}, {"case", s.value(1).toString()}, {"key", val(s.value(2))},
                               {"revision", s.value(3).toInt()}, {"complete", s.value(4).toInt() != 0},
                               {"source", QJsonObject{{"app", val(s.value(5))}, {"via", val(s.value(6))}, {"instrument", val(s.value(7))}, {"client", val(s.value(8))}}},
                               {"marked_by", val(s.value(9))}, {"validation", QJsonObject{{"status", s.value(10).toString()}}}, {"time", val(s.value(11))},
                               {"created", s.value(12).toString()}, {"updated", s.value(13).toString()},
                               {"subject", QJsonDocument::fromJson(s.value(14).toByteArray()).object()}, {"score", val(s.value(15))},
                               {"class", val(s.value(16))}, {"image_count", s.value(17).toInt()}, {"mark_count", s.value(18).toInt()},
                               {"event_count", s.value(19).toInt()}, {"first_image", val(s.value(20))}});
    }
    *answer = QJsonObject{{"records", out}, {"next", next.isEmpty() ? QJsonValue() : QJsonValue(next)}};
    return {};
}

Result TrainingStore::events(const QString &id, int after, int limit, QJsonObject *answer) const
{
    QJsonObject rec;
    QString folder;
    if (Result r = load(id, &rec, &folder); !r.ok()) return r;
    if (limit < 1 || limit > 5000) return bad(QStringLiteral("limit: 1 to 5000"));
    const QStringList lines = readLines(m_settings.root + QLatin1Char('/') + folder + QStringLiteral("/events.jsonl"));
    QJsonArray out;
    for (int i = std::max(0, after + 1); i < lines.size() && out.size() < limit; ++i) out.append(QJsonDocument::fromJson(lines.at(i).toUtf8()).object());
    *answer = QJsonObject{{"events", out}, {"count", int(lines.size())}};
    return {};
}

Result TrainingStore::history(const QString &id, QJsonObject *answer) const
{
    QJsonObject rec;
    QString folder;
    if (Result r = load(id, &rec, &folder); !r.ok()) return r;
    QJsonArray out;
    for (const QString &l : readLines(m_settings.root + QLatin1Char('/') + folder + QStringLiteral("/history.jsonl")))
        out.append(QJsonDocument::fromJson(l.toUtf8()).object());
    *answer = QJsonObject{{"history", out}};
    return {};
}

Result TrainingStore::revision(const QString &id, int n, QJsonObject *record) const
{
    QJsonObject rec;
    QString folder;
    if (Result r = load(id, &rec, &folder); !r.ok()) return r;
    if (!readObj(QStringLiteral("%1/%2/revisions/%3.json").arg(m_settings.root, folder).arg(n), record))
        return notFound(QStringLiteral("record %1 has no revision %2").arg(id).arg(n));
    return {};
}

// ---------------------------------------------------------------- review, append, complete

Result TrainingStore::reviewEdit(const QString &id, const QJsonObject &body, const QString &by, const QString &via, QJsonObject *record)
{
    QJsonObject rec;
    QString folder;
    if (Result r = load(id, &rec, &folder); !r.ok()) return r;
    if (!body.value("revision").isDouble()) return bad(QStringLiteral("revision: the revision you edited"));
    if (body.value("revision").toInt() != rec.value("revision").toInt())
        return Result::fail(409, QStringLiteral("revision_conflict"), QStringLiteral("record %1 is at revision %2").arg(id).arg(rec.value("revision").toInt()),
                            {{"revision", rec.value("revision")}});
    for (auto it = body.begin(); it != body.end(); ++it)
        if (!kFields.contains(it.key()) && it.key() != QLatin1String("revision") && it.key() != QLatin1String("note"))
            return bad(QStringLiteral("unknown field \"%1\"").arg(it.key()));
    const QJsonValue note = body.value("note");
    if (!note.isUndefined() && !note.isNull() && (!note.isString() || note.toString().size() > 2000)) return bad(QStringLiteral("note: at most 2000 characters"));
    const QJsonObject caseDef = trainingCase(rec.value("case").toString());
    QJsonObject fields;
    if (Result r = normalizeFields(caseDef, body, true, &fields); !r.ok()) return r;
    QStringList changed;
    for (auto it = fields.begin(); it != fields.end(); ++it) {
        if (rec.value(it.key()) == it.value()) continue;
        rec.insert(it.key(), it.value());
        changed << it.key();
    }
    if (changed.isEmpty()) {
        rec.remove(QStringLiteral("writer_sent"));
        *record = rec;
        return {};
    }
    if (Result r = checkRecord(caseDef, rec, false); !r.ok()) return r;
    const QString now = isoNow();
    const QString from = rec.value("validation").toObject().value("status").toString();
    rec.insert("revision", rec.value("revision").toInt() + 1);
    rec.insert("updated", now);
    rec.insert("updated_by", by);
    QJsonObject edited{{"status", "edited"}, {"by", by}, {"at", now}, {"note", note.isString() ? note : QJsonValue()}};
    const QJsonArray verdicts = rec.value("validation").toObject().value("images").toArray(); // per-view verdicts stay
    if (!verdicts.isEmpty()) edited.insert("images", verdicts);
    rec.insert("validation", edited);
    QString e;
    if (!save(rec, folder, {{"revision", rec.value("revision")}, {"at", now}, {"by", by}, {"via", via}, {"op", "review_edit"},
                            {"fields", QJsonArray::fromStringList(changed)}, {"status", QJsonObject{{"from", from}, {"to", "edited"}}},
                            {"note", note.isString() ? note : QJsonValue()}},
              true, &e))
        return Result::fail(500, QStringLiteral("internal"), e);
    rec.remove(QStringLiteral("writer_sent"));
    *record = rec;
    return {};
}

Result TrainingStore::validate(const QString &id, const QJsonObject &body, const QString &by, const QString &via, QJsonObject *record)
{
    QJsonObject rec;
    QString folder;
    if (Result r = load(id, &rec, &folder); !r.ok()) return r;
    for (auto it = body.begin(); it != body.end(); ++it)
        if (it.key() != QLatin1String("revision") && it.key() != QLatin1String("status") && it.key() != QLatin1String("note") && it.key() != QLatin1String("images"))
            return bad(QStringLiteral("unknown field \"%1\"").arg(it.key()));
    auto okStatus = [](const QString &s) { return s == QLatin1String("validated") || s == QLatin1String("rejected") || s == QLatin1String("unchecked"); };
    // The record's verdict, or verdicts on single images (one per view of an episode, §3.5), or both.
    const QJsonObject current = rec.value("validation").toObject();
    const bool hasStatus = body.contains("status");
    const QString status = hasStatus ? body.value("status").toString() : current.value("status").toString();
    if (hasStatus && !okStatus(status)) return bad(QStringLiteral("status: validated, rejected or unchecked"));
    if (!hasStatus && !body.contains("images")) return bad(QStringLiteral("status, images or both"));
    if (body.contains("images") && (!body.value("images").isArray() || body.value("images").toArray().isEmpty()))
        return bad(QStringLiteral("images: a non-empty list of {index, status, note?}"));
    if (!body.value("revision").isDouble()) return bad(QStringLiteral("revision: the revision you checked"));
    if (body.value("revision").toInt() != rec.value("revision").toInt())
        return Result::fail(409, QStringLiteral("revision_conflict"), QStringLiteral("record %1 is at revision %2").arg(id).arg(rec.value("revision").toInt()),
                            {{"revision", rec.value("revision")}});
    const QJsonValue note = body.value("note");
    if (!note.isUndefined() && !note.isNull() && (!note.isString() || note.toString().size() > 2000)) return bad(QStringLiteral("note: at most 2000 characters"));
    const QString now = isoNow();
    const int imageCount = int(rec.value("images").toArray().size());
    QMap<int, QJsonObject> verdicts;
    for (const auto &v : current.value("images").toArray()) verdicts.insert(v.toObject().value("index").toInt(), v.toObject());
    QJsonArray changedImages;
    QSet<int> seen;
    for (const auto &v : body.value("images").toArray()) {
        const QJsonObject in = v.toObject();
        for (auto it = in.begin(); it != in.end(); ++it)
            if (it.key() != QLatin1String("index") && it.key() != QLatin1String("status") && it.key() != QLatin1String("note"))
                return bad(QStringLiteral("images: unknown field \"%1\"").arg(it.key()));
        const int index = in.value("index").toInt(-1);
        if (!in.value("index").isDouble() || index < 0 || index >= imageCount)
            return bad(QStringLiteral("images: index %1 is not an image of the record (%2)").arg(in.value("index").toVariant().toString()).arg(imageCount));
        if (seen.contains(index)) return bad(QStringLiteral("images: index %1 twice").arg(index));
        seen.insert(index);
        const QString s = in.value("status").toString();
        if (!okStatus(s)) return bad(QStringLiteral("images[%1].status: validated, rejected or unchecked").arg(index));
        const QJsonValue n = in.value("note");
        if (!n.isUndefined() && !n.isNull() && (!n.isString() || n.toString().size() > 2000)) return bad(QStringLiteral("images[%1].note: at most 2000 characters").arg(index));
        if (s == QLatin1String("unchecked")) verdicts.remove(index);
        else verdicts.insert(index, QJsonObject{{"index", index}, {"status", s}, {"by", by}, {"at", now}, {"note", n.isString() ? n : QJsonValue()}});
        changedImages.append(QJsonObject{{"index", index}, {"status", s}});
    }
    const QString from = current.value("status").toString();
    rec.insert("revision", rec.value("revision").toInt() + 1);
    rec.insert("updated", now);
    rec.insert("updated_by", by);
    QJsonObject validation = hasStatus ? QJsonObject{{"status", status}, {"by", by}, {"at", now}, {"note", note.isString() ? note : QJsonValue()}}
                                       : QJsonObject{{"status", status}, {"by", current.value("by")}, {"at", current.value("at")}, {"note", current.value("note")}};
    QJsonArray verdictList;
    for (const QJsonObject &v : std::as_const(verdicts)) verdictList.append(v);
    if (!verdictList.isEmpty()) validation.insert("images", verdictList);
    rec.insert("validation", validation);
    QJsonObject line{{"revision", rec.value("revision")}, {"at", now}, {"by", by}, {"via", via}, {"op", "validate"}, {"fields", QJsonArray()}};
    if (hasStatus) { line.insert("status", QJsonObject{{"from", from}, {"to", status}}); line.insert("note", note.isString() ? note : QJsonValue()); }
    if (!changedImages.isEmpty()) line.insert("images", changedImages);
    QString e;
    if (!save(rec, folder, line, true, &e))
        return Result::fail(500, QStringLiteral("internal"), e);
    rec.remove(QStringLiteral("writer_sent"));
    *record = rec;
    return {};
}

Result TrainingStore::append(const QString &id, const QJsonObject &body, const TrainingActor &a, QJsonObject *answer)
{
    QJsonObject rec;
    QString folder;
    if (Result r = load(id, &rec, &folder); !r.ok()) return r;
    if (!sameWriter(rec, a)) return Result::fail(403, QStringLiteral("forbidden"), QStringLiteral("record %1 was written by another source").arg(id));
    for (auto it = body.begin(); it != body.end(); ++it)
        if (it.key() != QLatin1String("images") && it.key() != QLatin1String("events") && it.key() != QLatin1String("marks") && it.key() != QLatin1String("id")
            && it.key() != QLatin1String("case") && it.key() != QLatin1String("key"))
            return bad(QStringLiteral("unknown field \"%1\"").arg(it.key()));
    QJsonArray images = rec.value("images").toArray();
    const QString eventsPath = m_settings.root + QLatin1Char('/') + folder + QStringLiteral("/events.jsonl");
    const QStringList existing = body.contains("events") ? readLines(eventsPath) : QStringList();
    int eventCount = int(existing.size());
    QJsonArray marks = rec.value("marks").toArray();
    auto counts = [&] { return QJsonObject{{"image_count", int(images.size())}, {"event_count", eventCount}, {"mark_count", int(marks.size())}}; };
    // Check everything first: an append is all or nothing.
    int addImages = 0;
    QList<QJsonObject> newImages;
    for (const auto &v : body.value("images").toArray()) {
        const QJsonObject in = v.toObject();
        const int index = in.value("index").toInt(-1);
        QJsonObject n;
        if (Result r = normalizeImage(in, &n); !r.ok()) return r;
        const int have = int(images.size()) + int(newImages.size());
        if (!in.value("index").isDouble() || index < 0 || index > have)
            return Result::fail(409, QStringLiteral("conflict"), QStringLiteral("image index %1: the record has %2").arg(index).arg(have), counts());
        if (index < have) {
            const QJsonObject old = index < images.size() ? images.at(index).toObject() : newImages.at(index - images.size());
            if (old != n) return Result::fail(409, QStringLiteral("conflict"), QStringLiteral("image index %1 holds another entry").arg(index), counts());
            continue;
        }
        newImages << n;
        ++addImages;
    }
    QStringList newEvents;
    for (const auto &v : body.value("events").toArray()) {
        const QJsonObject in = v.toObject();
        const int index = in.value("index").toInt(-1);
        for (auto it = in.begin(); it != in.end(); ++it)
            if (it.key() != QLatin1String("index") && it.key() != QLatin1String("time") && it.key() != QLatin1String("kind") && it.key() != QLatin1String("data"))
                return bad(QStringLiteral("event: unknown field \"%1\"").arg(it.key()));
        if (!plainName(in.value("kind").toString())) return bad(QStringLiteral("event kind: a-z, 0-9, _ (at most 32)"));
        if (in.contains("time") && !in.value("time").isNull() && !fromIso(in.value("time").toString()).isValid()) return bad(QStringLiteral("event time: ISO 8601"));
        if (in.contains("data") && !in.value("data").isObject()) return bad(QStringLiteral("event data: a JSON object"));
        const QString line = QString::fromUtf8(compact(in));
        if (line.size() > kMaxEvent) return bad(QStringLiteral("an event is at most 32 KiB"));
        const int have = eventCount + int(newEvents.size());
        if (!in.value("index").isDouble() || index < 0 || index > have)
            return Result::fail(409, QStringLiteral("conflict"), QStringLiteral("event index %1: the record has %2").arg(index).arg(have), counts());
        if (index < have) {
            const QString old = index < eventCount ? existing.at(index) : newEvents.at(index - eventCount);
            if (QJsonDocument::fromJson(old.toUtf8()).object() != QJsonDocument::fromJson(line.toUtf8()).object())
                return Result::fail(409, QStringLiteral("conflict"), QStringLiteral("event index %1 holds another entry").arg(index), counts());
            continue;
        }
        newEvents << line;
    }
    // Marks (0.20.0): an episode's outlines come with its views, one append at a time; by index, as images.
    QList<QJsonObject> newMarks;
    for (const auto &v : body.value("marks").toArray()) {
        QJsonObject m = v.toObject();
        const int index = m.value("index").toInt(-1);
        const bool hasIndex = m.value("index").isDouble();
        m.remove(QStringLiteral("index"));
        const int have = int(marks.size()) + int(newMarks.size());
        if (!hasIndex || index < 0 || index > have)
            return Result::fail(409, QStringLiteral("conflict"), QStringLiteral("mark index %1: the record has %2").arg(index).arg(have), counts());
        if (index < have) {
            const QJsonObject old = index < marks.size() ? marks.at(index).toObject() : newMarks.at(index - marks.size());
            if (old != m) return Result::fail(409, QStringLiteral("conflict"), QStringLiteral("mark index %1 holds another entry").arg(index), counts());
            continue;
        }
        newMarks << m;
    }
    if (!newMarks.isEmpty()) {
        if (marks.size() + newMarks.size() > kMaxMarks) return bad(QStringLiteral("at most %1 marks").arg(kMaxMarks));
        QJsonObject candidate = rec;
        QJsonArray allImages = images, allMarks = marks;
        for (const QJsonObject &n : std::as_const(newImages)) allImages.append(n);
        for (const QJsonObject &m : std::as_const(newMarks)) allMarks.append(m);
        candidate.insert("images", allImages);
        candidate.insert("marks", allMarks);
        if (Result r = checkRecord(trainingCase(rec.value("case").toString()), candidate, false); !r.ok()) return r;
    }
    if (addImages == 0 && newEvents.isEmpty() && newMarks.isEmpty()) {
        *answer = counts();
        return {};
    }
    if (rec.value("complete").toBool()) return Result::fail(409, QStringLiteral("complete"), QStringLiteral("record %1 is complete: nothing more can be appended").arg(id), counts());
    if (images.size() + addImages > kMaxImages) return bad(QStringLiteral("at most %1 images").arg(kMaxImages));
    if (eventCount + newEvents.size() > kMaxEvents) return bad(QStringLiteral("at most %1 events").arg(kMaxEvents));
    QString e;
    for (const QString &l : std::as_const(newEvents)) {
        if (!appendText(eventsPath, l + QLatin1Char('\n'), &e)) return Result::fail(500, QStringLiteral("internal"), e);
    }
    eventCount += int(newEvents.size());
    for (const QJsonObject &n : std::as_const(newImages)) images.append(n);
    for (const QJsonObject &m : std::as_const(newMarks)) marks.append(m);
    rec.insert("images", images);
    rec.insert("marks", marks);
    rec.insert("event_count", eventCount);
    rec.insert("updated", isoNow());
    if (!save(rec, folder, {{"revision", rec.value("revision")}, {"at", rec.value("updated")}, {"by", a.person.isEmpty() ? QJsonValue() : QJsonValue(a.person)},
                            {"via", a.via}, {"op", "append"}, {"images", addImages}, {"events", int(newEvents.size())}, {"marks", int(newMarks.size())}},
              false, &e))
        return Result::fail(500, QStringLiteral("internal"), e);
    *answer = counts();
    return {};
}

Result TrainingStore::complete(const QString &id, const TrainingActor &a, QJsonObject *record)
{
    QJsonObject rec;
    QString folder;
    if (Result r = load(id, &rec, &folder); !r.ok()) return r;
    if (!sameWriter(rec, a)) return Result::fail(403, QStringLiteral("forbidden"), QStringLiteral("record %1 was written by another source").arg(id));
    if (!rec.value("complete").toBool()) {
        if (Result r = checkRecord(trainingCase(rec.value("case").toString()), rec, true); !r.ok()) return r;
        rec.insert("complete", true);
        rec.insert("revision", rec.value("revision").toInt() + 1);
        rec.insert("updated", isoNow());
        rec.insert("updated_by", a.person.isEmpty() ? QJsonValue() : QJsonValue(a.person));
        QString e;
        if (!save(rec, folder, {{"revision", rec.value("revision")}, {"at", rec.value("updated")}, {"by", rec.value("updated_by")}, {"via", a.via},
                                {"op", "complete"}, {"fields", QJsonArray{QStringLiteral("complete")}}},
                  true, &e))
            return Result::fail(500, QStringLiteral("internal"), e);
    }
    rec.remove(QStringLiteral("writer_sent"));
    *record = rec;
    return {};
}

// ---------------------------------------------------------------- check and repair

QJsonObject TrainingStore::check()
{
    QSqlDatabase db = QSqlDatabase::database(m_conn);
    QHash<QString, int> before;
    {
        QSqlQuery q(db);
        if (q.exec(QStringLiteral("SELECT id, revision FROM records")))
            while (q.next()) before.insert(q.value(0).toString(), q.value(1).toInt());
    }
    QSqlQuery q(db);
    q.exec(QStringLiteral("DELETE FROM records"));
    q.exec(QStringLiteral("DELETE FROM links"));
    q.exec(QStringLiteral("DELETE FROM record_images"));
    int records = 0, repaired = 0, bad = 0;
    QSet<QString> used;
    QDirIterator it(m_settings.root + QStringLiteral("/records"), {QStringLiteral("record.json")}, QDir::Files, QDirIterator::Subdirectories);
    while (it.hasNext()) {
        const QString path = it.next();
        QJsonObject rec;
        if (!readObj(path, &rec) || !isId(rec.value("id").toString())) {
            ++bad;
            qWarning().noquote() << "training check:" << path << "cannot be read";
            continue;
        }
        const QString folder = QDir(m_settings.root).relativeFilePath(QFileInfo(path).path());
        QString e;
        if (!index(rec, folder, &e)) {
            ++bad;
            qWarning().noquote() << "training check:" << path << e;
            continue;
        }
        ++records;
        const QString id = rec.value("id").toString();
        if (before.value(id, -1) != rec.value("revision").toInt()) ++repaired;
        before.remove(id);
        for (const auto &iv : rec.value("images").toArray()) used.insert(iv.toObject().value("sha256").toString());
    }
    repaired += int(before.size()); // index rows with no folder
    // Images no record uses, 24 h after their upload; unfinished uploads after 24 h.
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    int imagesRemoved = 0, partsRemoved = 0;
    QDirIterator img(m_settings.root + QStringLiteral("/images"), {QStringLiteral("*.json")}, QDir::Files, QDirIterator::Subdirectories);
    while (img.hasNext()) {
        const QString path = img.next();
        QJsonObject info;
        if (!readObj(path, &info)) continue;
        const QString sha = info.value("sha256").toString();
        if (used.contains(sha) || now - fromIso(info.value("first_seen").toString()).toMSecsSinceEpoch() < kSweepAfterMs) continue;
        QFile::remove(imagePath(sha, info.value("type").toString()));
        QFile::remove(path);
        for (const QString &p : QDir(QStringLiteral("%1/previews/%2").arg(m_settings.root, sha.left(2))).entryList({sha + QStringLiteral("-*")}, QDir::Files))
            QFile::remove(QStringLiteral("%1/previews/%2/%3").arg(m_settings.root, sha.left(2), p));
        ++imagesRemoved;
    }
    for (const QFileInfo &fi : QDir(m_settings.root + QStringLiteral("/incoming")).entryInfoList(QDir::Files)) {
        if (now - fi.lastModified().toMSecsSinceEpoch() < kSweepAfterMs) continue;
        QFile::remove(fi.filePath());
        if (fi.suffix() == QLatin1String("part")) ++partsRemoved;
    }
    return {{"records", records}, {"indexed", records}, {"repaired", repaired}, {"unreadable", bad},
            {"images_removed", imagesRemoved}, {"parts_removed", partsRemoved}};
}

}
