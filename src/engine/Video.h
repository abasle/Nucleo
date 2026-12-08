#pragma once
#include <QByteArray>
#include <QHash>
#include <QImage>
#include <QJsonObject>
#include <QList>
#include <QObject>
#include <QTimer>
#include <deque>
#include <functional>
#include <memory>

namespace nucleo {

// Live video from an instrument agent (docs/instruments.md §10): frames are kept in memory only, the newest
// ones, and handed to whoever asks (MFF's live view, an AI turn). Nothing here is written to disk.

// One frame as the agent sent it: [L: uint32 little-endian][header: L bytes of UTF-8 JSON][image bytes].
struct VideoFrame {
    qint64 seq = 0;          // the agent's
    qint64 receivedMs = 0;
    QString received;        // ISO 8601 UTC
    QJsonObject header;
    QByteArray image;        // the image bytes as sent
    QString encoding;        // raw | png | jpeg | webp
    int width = 0, height = 0, bits = 8, stride = 0, offset = 0;
    mutable QHash<QString, QByteArray> renders; // "<format>:<max_side>:<quality>" -> bytes (made once per frame)
    qint64 bytes() const { return image.size() + 2048; }
};
using FramePtr = std::shared_ptr<const VideoFrame>;

constexpr qsizetype kMaxFrameMessageBytes = 16 * 1024 * 1024; // one frame message, auth line and header included

bool parseFramePayload(const QByteArray &payload, VideoFrame *out, QString *error);
// The frame as an image: raw greyscale of more than 8 bits is 16-bit; png, jpeg and webp are decoded.
QImage decodeFrame(const VideoFrame &f, QString *error);
// The frame as "jpeg" or "png", 8-bit (16-bit greyscale stretched from its 2nd to 98th percentile), its longer side
// at most maxSide (0: as it is). Made once per frame and settings, then kept with the frame.
bool renderFrame(const VideoFrame &f, const QString &format, int maxSide, int quality, QByteArray *out, QString *error);

// What the agent should send (docs/instruments.md §10.3).
struct VideoProfile {
    int maxFps = 0;                    // 0: send nothing
    int maxSide = 0;                   // 0: full size
    QString encoding = QStringLiteral("raw");
    int quality = 90;
    QString reason = QStringLiteral("idle"); // idle | ai | viewer | ladder_down | ladder_up
    QJsonObject toJson() const;
    bool sameAs(const VideoProfile &o) const { return maxFps == o.maxFps && maxSide == o.maxSide && encoding == o.encoding && quality == o.quality; }
};

class VideoChannel : public QObject {
    Q_OBJECT
public:
    struct Settings {
        int maxFps = 10;     // registration "video": {"max_fps"}
        int aiFps = 5;       // while an AI session is open ("ai_fps")
        qint64 ringMs = 2000;
        qint64 ringBytes = 64LL * 1024 * 1024;
    };
    explicit VideoChannel(Settings s, QObject *parent = nullptr);
    ~VideoChannel() override;

    // Stores a frame. False when the payload is malformed (error says why).
    bool add(const QByteArray &payload, FramePtr *out, QString *error);
    FramePtr frame(qint64 seq) const;
    FramePtr latest() const;
    // The first frame, from now on, for which match() is true; done(nullptr) after timeoutMs.
    void waitFor(std::function<bool(const VideoFrame &)> match, int timeoutMs, std::function<void(FramePtr)> done);
    // A viewer (e.g. "<user>@<address>"): the newest frame with seq > after, waiting up to waitMs for one. A viewer
    // that asked in the last 5 s is demand at its fps.
    void viewerFrame(const QString &viewer, qint64 after, int waitMs, int fps, std::function<void(FramePtr)> done);
    void setAiSessions(int n);
    VideoProfile profile() const { return m_profile; }
    QJsonObject status() const;
    void tick(); // every second: viewers, the ladder, statistics
    void cancelWaits();

signals:
    void profileChanged(const VideoProfile &p);
    void stats(const QJsonObject &s); // a "video" stream entry

private:
    struct Wait { std::function<bool(const VideoFrame &)> match; std::function<void(FramePtr)> done; QTimer *timer = nullptr; };
    void prune();
    void updateProfile(const QString &reason);
    int demandFps(QString *why) const;
    QJsonObject statsJson() const;

    Settings m_s;
    std::deque<FramePtr> m_ring;
    qint64 m_ringBytes = 0;
    qint64 m_lastSeq = -1;
    QList<std::shared_ptr<Wait>> m_waits;
    QHash<QString, QPair<qint64, int>> m_viewers; // viewer -> (last pull ms, fps)
    int m_aiSessions = 0;
    VideoProfile m_profile;
    int m_rung = 0;              // the ladder: 0 raw full size, 1 JPEG full size, 2 JPEG half size, 3.. half the frame rate each
    qint64 m_rungChangedMs = 0;
    qint64 m_lastDropMs = 0;
    int m_nativeLong = 0;        // the longer side of the last frame
    // Counts for the statistics and the ladder: per second, the last 10 s.
    struct Second { qint64 frames = 0, bytes = 0, dropped = 0; };
    std::deque<Second> m_seconds;
    Second m_now;
    qint64 m_totalFrames = 0, m_totalDropped = 0;
    int m_statsTicks = 0;
};

}
