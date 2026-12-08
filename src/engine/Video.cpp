#include "Video.h"
#include "ImagePreview.h"

#include "nucleo/core/Time.h"

#include <QBuffer>
#include <QDateTime>
#include <QJsonDocument>
#include <QtEndian>
#include <algorithm>

namespace nucleo {

namespace {
qint64 nowMs() { return QDateTime::currentMSecsSinceEpoch(); }
constexpr qint64 kViewerMs = 5000;        // a viewer counts as demand this long after its last pull
constexpr qint64 kLadderWindowS = 3;      // seconds of shortfall before stepping down
constexpr qint64 kLadderUpMs = 30000;     // seconds without drops before trying one rung up
constexpr int kStatsEveryS = 10;
}

bool parseFramePayload(const QByteArray &payload, VideoFrame *out, QString *error)
{
    if (payload.size() < 4) { *error = QStringLiteral("frame shorter than its 4-byte header length"); return false; }
    const quint32 len = qFromLittleEndian<quint32>(payload.constData());
    if (len == 0 || qint64(len) > payload.size() - 4) { *error = QStringLiteral("frame header length %1 does not fit the message").arg(len); return false; }
    QJsonParseError pe;
    const QJsonDocument d = QJsonDocument::fromJson(payload.mid(4, len), &pe);
    if (!d.isObject()) { *error = QStringLiteral("frame header is not a JSON object: %1").arg(pe.errorString()); return false; }
    const QJsonObject h = d.object();
    VideoFrame f;
    f.header = h;
    f.image = payload.mid(4 + len);
    if (!h.value("seq").isDouble() || h.value("seq").toDouble() < 0) { *error = QStringLiteral("frame header: seq (a number >= 0) is required"); return false; }
    f.seq = h.value("seq").toInteger();
    f.encoding = h.value("encoding").toString();
    static const QStringList encodings{"raw", "png", "jpeg", "webp"};
    if (!encodings.contains(f.encoding)) { *error = QStringLiteral("frame header: encoding must be raw, png, jpeg or webp"); return false; }
    f.width = h.value("width").toInt();
    f.height = h.value("height").toInt();
    if (f.width < 1 || f.height < 1 || f.width > 16384 || f.height > 16384) { *error = QStringLiteral("frame header: width and height must be 1-16384"); return false; }
    if (f.image.isEmpty()) { *error = QStringLiteral("frame without image bytes"); return false; }
    if (f.encoding == QLatin1String("raw")) {
        f.bits = h.value("bits").toInt(0);
        if (f.bits < 1 || f.bits > 16) { *error = QStringLiteral("frame header: bits must be 1-16 for raw frames"); return false; }
        const int bpp = f.bits > 8 ? 2 : 1;
        f.stride = h.value("stride").toInt(f.width * bpp);
        f.offset = h.value("offset").toInt(0);
        if (f.stride < f.width * bpp || f.offset < 0
            || qint64(f.offset) + qint64(f.stride) * (f.height - 1) + qint64(f.width) * bpp > f.image.size()) {
            *error = QStringLiteral("raw frame: %1 bytes do not hold %2 x %3 pixels of %4 bits (stride %5, offset %6)")
                         .arg(f.image.size()).arg(f.width).arg(f.height).arg(f.bits).arg(f.stride).arg(f.offset);
            return false;
        }
    }
    *out = std::move(f);
    return true;
}

QImage decodeFrame(const VideoFrame &f, QString *error)
{
    if (f.encoding != QLatin1String("raw")) {
        QImage img = QImage::fromData(f.image);
        if (img.isNull()) *error = QStringLiteral("cannot decode the %1 frame").arg(f.encoding);
        return img;
    }
    const bool wide = f.bits > 8;
    QImage img(f.width, f.height, wide ? QImage::Format_Grayscale16 : QImage::Format_Grayscale8);
    const uchar *src = reinterpret_cast<const uchar *>(f.image.constData()) + f.offset;
    for (int y = 0; y < f.height; ++y) {
        const uchar *row = src + qint64(y) * f.stride;
        if (wide) {
            auto *o = reinterpret_cast<quint16 *>(img.scanLine(y));
            for (int x = 0; x < f.width; ++x) o[x] = qFromLittleEndian<quint16>(row + 2 * x);
        } else {
            memcpy(img.scanLine(y), row, size_t(f.width));
        }
    }
    return img;
}

bool renderFrame(const VideoFrame &f, const QString &format, int maxSide, int quality, QByteArray *out, QString *error)
{
    const QString key = QStringLiteral("%1:%2:%3").arg(format).arg(maxSide).arg(quality);
    const auto it = f.renders.constFind(key);
    if (it != f.renders.constEnd()) { *out = it.value(); return true; }
    if (format != QLatin1String("jpeg") && format != QLatin1String("png")) { *error = QStringLiteral("format must be jpeg or png"); return false; }
    QImage img = decodeFrame(f, error);
    if (img.isNull()) return false;
    if (img.format() == QImage::Format_Grayscale16) img = stretch16(img);
    else if (img.format() != QImage::Format_Grayscale8) img = img.convertToFormat(QImage::Format_RGB32);
    if (maxSide > 0 && std::max(img.width(), img.height()) > maxSide)
        img = img.scaled(maxSide, maxSide, Qt::KeepAspectRatio, Qt::SmoothTransformation);
    QByteArray bytes;
    QBuffer buf(&bytes);
    buf.open(QIODevice::WriteOnly);
    if (!img.save(&buf, format == QLatin1String("jpeg") ? "JPEG" : "PNG", format == QLatin1String("jpeg") ? std::clamp(quality, 1, 100) : -1)) {
        *error = QStringLiteral("cannot encode the frame as %1").arg(format);
        return false;
    }
    f.renders.insert(key, bytes);
    *out = bytes;
    return true;
}

QJsonObject VideoProfile::toJson() const
{
    return {{"max_fps", maxFps}, {"max_side", maxSide}, {"encoding", encoding}, {"quality", quality}, {"reason", reason}};
}

VideoChannel::VideoChannel(Settings s, QObject *parent) : QObject(parent), m_s(s) {}

VideoChannel::~VideoChannel()
{
    for (auto &w : m_waits) if (w->timer) w->timer->stop();
}

bool VideoChannel::add(const QByteArray &payload, FramePtr *out, QString *error)
{
    auto f = std::make_shared<VideoFrame>();
    if (!parseFramePayload(payload, f.get(), error)) return false;
    f->receivedMs = nowMs();
    f->received = isoNow();
    // A sequence number that does not go up: the agent started again; its earlier frames are dropped.
    if (f->seq <= m_lastSeq) {
        m_ring.clear();
        m_ringBytes = 0;
    }
    m_lastSeq = f->seq;
    // The camera's own size, from frames sent at full size (the half-size rung is half of it).
    if (m_profile.maxSide == 0) m_nativeLong = std::max(f->width, f->height);
    const qint64 dropped = std::max<qint64>(0, f->header.value("dropped").toInteger(0));
    m_now.frames++;
    m_now.bytes += f->image.size();
    m_now.dropped += dropped;
    m_totalFrames++;
    m_totalDropped += dropped;
    if (dropped > 0) m_lastDropMs = nowMs();
    FramePtr p = f;
    m_ring.push_back(p);
    m_ringBytes += p->bytes();
    prune();
    if (out) *out = p;
    // Waiting turns, then waiting viewers, in order.
    for (const auto &w : QList<std::shared_ptr<Wait>>(m_waits)) {
        if (!m_waits.contains(w) || !w->match(*p)) continue;
        m_waits.removeOne(w);
        if (w->timer) { w->timer->stop(); w->timer->deleteLater(); }
        w->done(p);
    }
    return true;
}

void VideoChannel::prune()
{
    // The newest frame always stays; older ones go after ringMs or beyond ringBytes.
    const qint64 newest = m_ring.empty() ? 0 : m_ring.back()->receivedMs;
    while (m_ring.size() > 1 && (newest - m_ring.front()->receivedMs > m_s.ringMs || m_ringBytes > m_s.ringBytes)) {
        m_ringBytes -= m_ring.front()->bytes();
        m_ring.pop_front();
    }
}

FramePtr VideoChannel::frame(qint64 seq) const
{
    for (auto it = m_ring.rbegin(); it != m_ring.rend(); ++it)
        if ((*it)->seq == seq) return *it;
    return {};
}

FramePtr VideoChannel::latest() const { return m_ring.empty() ? FramePtr() : m_ring.back(); }

void VideoChannel::waitFor(std::function<bool(const VideoFrame &)> match, int timeoutMs, std::function<void(FramePtr)> done)
{
    auto w = std::make_shared<Wait>();
    w->match = std::move(match);
    w->done = std::move(done);
    w->timer = new QTimer(this);
    w->timer->setSingleShot(true);
    std::weak_ptr<Wait> weak = w;
    connect(w->timer, &QTimer::timeout, this, [this, weak] {
        auto w = weak.lock();
        if (!w || !m_waits.contains(w)) return;
        m_waits.removeOne(w);
        w->timer->deleteLater();
        w->done(FramePtr());
    });
    w->timer->start(std::max(0, timeoutMs));
    m_waits << w;
}

void VideoChannel::viewerFrame(const QString &viewer, qint64 after, int waitMs, int fps, std::function<void(FramePtr)> done)
{
    const bool wasDemand = demandFps(nullptr) > 0;
    const int oldFps = m_viewers.contains(viewer) ? m_viewers.value(viewer).second : -1;
    m_viewers.insert(viewer, {nowMs(), std::clamp(fps, 1, std::max(1, m_s.maxFps))});
    if (!wasDemand || oldFps != m_viewers.value(viewer).second) updateProfile(QStringLiteral("viewer"));
    const FramePtr l = latest();
    if (l && l->seq > after) { done(l); return; }
    waitFor([after](const VideoFrame &f) { return f.seq > after; }, waitMs, std::move(done));
}

void VideoChannel::setAiSessions(int n)
{
    if (n == m_aiSessions) return;
    m_aiSessions = n;
    updateProfile(QStringLiteral("ai"));
}

int VideoChannel::demandFps(QString *why) const
{
    int fps = 0;
    QString reason = QStringLiteral("idle");
    const qint64 now = nowMs();
    for (auto it = m_viewers.begin(); it != m_viewers.end(); ++it)
        if (now - it.value().first <= kViewerMs && it.value().second > fps) { fps = it.value().second; reason = QStringLiteral("viewer"); }
    if (m_aiSessions > 0 && m_s.aiFps > fps) { fps = m_s.aiFps; reason = QStringLiteral("ai"); }
    fps = std::min(fps, m_s.maxFps);
    if (why) *why = reason;
    return fps;
}

void VideoChannel::updateProfile(const QString &reason)
{
    QString why;
    const int fps = demandFps(&why);
    VideoProfile p;
    if (fps == 0) {
        p.reason = QStringLiteral("idle");
        m_rung = 0; // demand starts again at full quality
    } else {
        p.reason = reason == QLatin1String("ladder_down") || reason == QLatin1String("ladder_up") ? reason : why;
        p.maxFps = fps;
        if (m_rung >= 1) { p.encoding = QStringLiteral("jpeg"); p.quality = 90; }
        if (m_rung >= 2) p.maxSide = std::max(64, (m_nativeLong > 0 ? m_nativeLong : 1024) / 2);
        if (m_rung >= 3) p.maxFps = std::max(1, fps >> (m_rung - 2));
    }
    if (p.sameAs(m_profile)) { m_profile.reason = p.reason; return; }
    m_profile = p;
    emit profileChanged(m_profile);
    emit stats(statsJson());
}

QJsonObject VideoChannel::statsJson() const
{
    qint64 frames = m_now.frames, bytes = m_now.bytes, dropped = m_now.dropped;
    for (const auto &s : m_seconds) { frames += s.frames; bytes += s.bytes; dropped += s.dropped; }
    const double secs = double(m_seconds.size() + 1);
    int viewers = 0;
    for (auto it = m_viewers.begin(); it != m_viewers.end(); ++it) if (nowMs() - it.value().first <= kViewerMs) viewers++;
    return {{"kind", "video"}, {"fps_in", frames / secs}, {"bytes_per_s", qint64(bytes / secs)}, {"dropped", dropped},
            {"profile", m_profile.toJson()}, {"rung", m_rung}, {"viewers", viewers}, {"ai_sessions", m_aiSessions},
            {"frames_total", m_totalFrames}, {"dropped_total", m_totalDropped}};
}

QJsonObject VideoChannel::status() const
{
    QJsonObject s = statsJson();
    s.remove("kind");
    const FramePtr l = latest();
    s.insert("ring", QJsonObject{{"frames", qint64(m_ring.size())}, {"bytes", m_ringBytes}});
    if (l) s.insert("latest", QJsonObject{{"seq", l->seq}, {"received", l->received}, {"width", l->width}, {"height", l->height},
                                          {"encoding", l->encoding}, {"bits", l->bits}});
    return s;
}

void VideoChannel::tick()
{
    m_seconds.push_back(m_now);
    m_now = {};
    while (m_seconds.size() > 10) m_seconds.pop_front();
    const qint64 now = nowMs();
    // Viewers gone quiet stop counting.
    bool viewersChanged = false;
    for (auto it = m_viewers.begin(); it != m_viewers.end();) {
        if (now - it.value().first > kViewerMs) { it = m_viewers.erase(it); viewersChanged = true; }
        else ++it;
    }
    if (viewersChanged) updateProfile(QStringLiteral("viewer"));
    // The ladder (§10.3): frames arriving short of the profile's rate while the agent drops frames for want of a
    // credit means the link cannot carry them: one rung down. 30 s without drops: one rung up.
    if (m_profile.maxFps > 0 && now - m_rungChangedMs >= kLadderWindowS * 1000 && qint64(m_seconds.size()) >= kLadderWindowS) {
        qint64 frames = 0, dropped = 0;
        for (qint64 i = qint64(m_seconds.size()) - kLadderWindowS; i < qint64(m_seconds.size()); ++i) {
            frames += m_seconds[size_t(i)].frames;
            dropped += m_seconds[size_t(i)].dropped;
        }
        const double fps = double(frames) / double(kLadderWindowS);
        const bool lowest = m_rung >= 2 && m_profile.maxFps <= 1;
        if (dropped > 0 && fps < 0.8 * m_profile.maxFps && !lowest) {
            m_rung++;
            m_rungChangedMs = now;
            updateProfile(QStringLiteral("ladder_down"));
        } else if (m_rung > 0 && now - m_rungChangedMs >= kLadderUpMs && now - m_lastDropMs >= kLadderUpMs) {
            m_rung--;
            m_rungChangedMs = now;
            updateProfile(QStringLiteral("ladder_up"));
        }
    }
    // Statistics every 10 s while frames arrive.
    if (++m_statsTicks >= kStatsEveryS) {
        m_statsTicks = 0;
        qint64 frames = 0;
        for (const auto &s : m_seconds) frames += s.frames;
        if (frames > 0) emit stats(statsJson());
    }
}

void VideoChannel::cancelWaits()
{
    const auto waits = m_waits;
    m_waits.clear();
    for (const auto &w : waits) {
        if (w->timer) { w->timer->stop(); w->timer->deleteLater(); }
        w->done(FramePtr());
    }
}

}
