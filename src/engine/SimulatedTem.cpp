#include "SimulatedTem.h"
#include "Instruments.h"

#include "nucleo/core/Time.h"
#include "nucleo/core/Version.h"

#include <QDateTime>
#include <QJsonArray>
#include <QJsonDocument>
#include <QtEndian>
#include <QRandomGenerator>
#include <QUuid>
#include <cmath>

namespace nucleo {

namespace {
qint64 nowMs() { return QDateTime::currentMSecsSinceEpoch(); }
QJsonObject arg(const char *name, const char *type, const QString &range) { return {{"name", name}, {"type", type}, {"range", range}}; }
}

SimulatedTem::SimulatedTem(Instrument *instrument) : QObject(nullptr), m_inst(instrument) // owned by Instrument::m_sim
{
    m_state = {{"magnification", 105000}, {"defocus_um", -1.5}, {"spot_size", 7},
               {"stage", QJsonObject{{"x_um", 0.0}, {"y_um", 0.0}, {"z_um", 0.0}, {"alpha_deg", 0.0}}},
               {"column_valves_open", false}, {"beam_blanked", true}, {"vacuum_pa", 2.1e-6}, {"busy", false}};
    const QJsonArray commands{
        QJsonObject{{"name", "get_state"}, {"description", "Full state"}, {"control", false}, {"args", QJsonArray()}},
        QJsonObject{{"name", "set_magnification"}, {"description", "Set the magnification"}, {"args", QJsonArray{arg("value", "integer", "50-1500000")}}},
        QJsonObject{{"name", "set_defocus"}, {"description", "Set the defocus"}, {"args", QJsonArray{arg("um", "real", "-20..20")}}},
        QJsonObject{{"name", "set_spot_size"}, {"description", "Set the spot size"}, {"args", QJsonArray{arg("value", "integer", "1-11")}}},
        QJsonObject{{"name", "move_stage"}, {"description", "Move the stage (50 µm/s, 5°/s); progress events"},
                    {"args", QJsonArray{arg("x_um", "real", "-1000..1000"), arg("y_um", "real", "-1000..1000"), arg("z_um", "real", "-300..300"), arg("alpha_deg", "real", "-70..70")}}},
        QJsonObject{{"name", "column_valves"}, {"description", "Open or close the column valves"}, {"args", QJsonArray{arg("open", "boolean", "")}}},
        QJsonObject{{"name", "beam_blank"}, {"description", "Blank or unblank the beam"}, {"args", QJsonArray{arg("blanked", "boolean", "")}}},
        QJsonObject{{"name", "acquire_image"}, {"description", "Expose (valves must be open); exposure events"}, {"args", QJsonArray{arg("exposure_s", "real", "0.1-60")}}},
        QJsonObject{{"name", "abort"}, {"description", "Stop the stage move or exposure in progress"}, {"args", QJsonArray()}},
        QJsonObject{{"name", "fail"}, {"description", "Always fails (error test)"}, {"args", QJsonArray{arg("message", "text", "")}}},
        QJsonObject{{"name", "beam_shift"}, {"description", "Shift the beam by dx, dy frame pixels (the simulated Flucam shows it)"},
                    {"args", QJsonArray{arg("dx_px", "real", "-500..500"), arg("dy_px", "real", "-500..500")}}},
    };
    m_state.insert("beam_shift_px", QJsonObject{{"x", m_beamX}, {"y", m_beamY}});
    m_state.insert("screen_inserted", true);
    m_inst->hello({{"agent", "simulator"}, {"version", QStringLiteral(NUCLEO_VERSION)}, {"commands", commands}}, QStringLiteral("internal"));
    m_inst->postState({{"state", m_state}}, QStringLiteral("internal"));
    startSession();
    connect(&m_poll, &QTimer::timeout, this, &SimulatedTem::pollOnce);
    m_poll.start(200);
    connect(&m_periodic, &QTimer::timeout, this, [this] {
        if (!m_online) return;
        // Vacuum drifts a little.
        const double v = m_state.value("vacuum_pa").toDouble() * (1.0 + (QRandomGenerator::global()->generateDouble() - 0.5) * 0.04);
        m_state.insert("vacuum_pa", v);
        publishState();
    });
    m_periodic.start(10000);
    connect(&m_frames, &QTimer::timeout, this, &SimulatedTem::sendFrame);
    connect(m_inst->video(), &VideoChannel::profileChanged, this, &SimulatedTem::setProfile);
    connect(&m_action, &QTimer::timeout, this, [this] {
        const qint64 elapsed = nowMs() - m_actionStart;
        const double f = std::min(1.0, double(elapsed) / double(std::max<qint64>(m_actionMs, 1)));
        if (m_actionKind == QLatin1String("move")) {
            QJsonObject pos;
            for (const char *k : {"x_um", "y_um", "z_um", "alpha_deg"})
                pos.insert(QLatin1String(k), m_from.value(QLatin1String(k)).toDouble() + f * (m_to.value(QLatin1String(k)).toDouble() - m_from.value(QLatin1String(k)).toDouble()));
            event(QStringLiteral("progress"), {{"fraction", f}, {"stage", pos}}, m_actionId);
        } else {
            event(QStringLiteral("exposure"), {{"fraction", f}}, m_actionId);
        }
        if (f >= 1.0) finishAction(false);
    });
}

void SimulatedTem::setOnline(bool online)
{
    // Offline ends the simulated run (its session_end waits in the outbox); online starts a new one.
    if (!online && m_online) endSession();
    m_online = online;
    if (online) {
        // Like a real agent: what was produced while disconnected is sent now, in order.
        const auto pending = m_outbox;
        m_outbox.clear();
        for (const auto &f : pending) f();
        m_inst->postState({{"state", m_state}}, QStringLiteral("internal"));
        startSession();
    }
}

void SimulatedTem::logLine(const QString &kind, QJsonObject data)
{
    data.insert("session", m_session);
    const QJsonObject e{{"id", QUuid::createUuid().toString(QUuid::WithoutBraces)}, {"time", isoNow()}, {"kind", kind},
                        {"command_id", QString()}, {"data", data}};
    send([this, e] { m_inst->log(QJsonArray{e}, QStringLiteral("internal")); });
}

void SimulatedTem::startSession()
{
    m_session = QUuid::createUuid().toString(QUuid::WithoutBraces);
    m_sessionStarted = isoNow();
    logLine(QStringLiteral("session_start"), {{"agent", "simulator"}, {"version", QStringLiteral(NUCLEO_VERSION)}});
}

void SimulatedTem::endSession()
{
    // The session file: what a run looked like when it closed (here the state and the times).
    logLine(QStringLiteral("session_end"), {{"started", m_sessionStarted}, {"ended", isoNow()}, {"state", m_state},
                                            {"window", QJsonObject{{"title", "TemControl (simulated)"}}}});
}

void SimulatedTem::pollOnce()
{
    if (!m_online || m_polling) return;
    m_polling = true;
    // Same path as an HTTP agent: a poll that returns at once (the timer polls again).
    m_inst->poll(QStringLiteral("simulator"), 0, QStringLiteral("internal"), [this](const QJsonObject &answer) {
        m_polling = false;
        const QJsonArray cmds = answer.value("commands").toArray();
        QStringList ids;
        for (const auto &c : cmds) ids << c.toObject().value("id").toString();
        if (!ids.isEmpty()) m_inst->ack(ids, QStringLiteral("internal"));
        for (const auto &c : cmds) execute(c.toObject());
    });
}

void SimulatedTem::send(std::function<void()> f)
{
    if (m_online) f(); else m_outbox << std::move(f);
}

void SimulatedTem::replyOk(const QString &id, const QJsonObject &result)
{
    send([this, id, result] { m_inst->reply({{"id", id}, {"ok", true}, {"result", result}}, QStringLiteral("internal")); });
}

void SimulatedTem::replyError(const QString &id, const QString &error)
{
    send([this, id, error] { m_inst->reply({{"id", id}, {"ok", false}, {"error", error}}, QStringLiteral("internal")); });
}

void SimulatedTem::event(const QString &kind, const QJsonObject &data, const QString &commandId)
{
    const QJsonObject e{{"id", QUuid::createUuid().toString(QUuid::WithoutBraces)}, {"time", isoNow()},
                        {"kind", kind}, {"command_id", commandId}, {"data", data}};
    send([this, e] { m_inst->events(QJsonArray{e}, QStringLiteral("internal")); });
}

void SimulatedTem::publishState()
{
    const QJsonObject st = m_state;
    send([this, st] { m_inst->postState({{"state", st}}, QStringLiteral("internal")); });
}

void SimulatedTem::finishAction(bool aborted)
{
    m_action.stop();
    const QString id = m_actionId, kind = m_actionKind;
    m_actionId.clear();
    m_actionKind.clear();
    m_state.insert("busy", false);
    if (kind == QLatin1String("move")) {
        if (aborted) {
            const double f = std::min(1.0, double(nowMs() - m_actionStart) / double(std::max<qint64>(m_actionMs, 1)));
            QJsonObject pos;
            for (const char *k : {"x_um", "y_um", "z_um", "alpha_deg"})
                pos.insert(QLatin1String(k), m_from.value(QLatin1String(k)).toDouble() + f * (m_to.value(QLatin1String(k)).toDouble() - m_from.value(QLatin1String(k)).toDouble()));
            m_state.insert("stage", pos);
            publishState();
            replyError(id, QStringLiteral("aborted"));
        } else {
            m_state.insert("stage", m_to);
            publishState();
            replyOk(id, {{"stage", m_to}});
        }
    } else if (kind == QLatin1String("expose")) {
        publishState();
        if (aborted) replyError(id, QStringLiteral("aborted"));
        else replyOk(id, {{"image_id", QStringLiteral("sim-%1").arg(++m_images, 6, 10, QLatin1Char('0'))}, {"exposure_s", m_to.value("exposure_s")}});
    }
}

void SimulatedTem::execute(const QJsonObject &cmd)
{
    const QString id = cmd.value("id").toString();
    const QString name = cmd.value("command").toString();
    const QJsonObject a = cmd.value("args").toObject();
    auto later = [this](int ms, std::function<void()> f) { QTimer::singleShot(ms, this, std::move(f)); };
    auto inRange = [&](const char *key, double lo, double hi, double *out) {
        if (!a.value(QLatin1String(key)).isDouble()) return false;
        *out = a.value(QLatin1String(key)).toDouble();
        return *out >= lo && *out <= hi;
    };
    const bool busy = !m_actionId.isEmpty();
    logLine(QStringLiteral("sim_command"), {{"command", name}, {"args", a}, {"command_id", id}});
    double v = 0;
    if (name == QLatin1String("get_state")) {
        replyOk(id, m_state);
    } else if (name == QLatin1String("set_magnification")) {
        if (!inRange("value", 50, 1500000, &v)) { replyError(id, QStringLiteral("value must be 50-1500000")); return; }
        later(300, [this, id, v] { m_state.insert("magnification", qint64(v)); publishState(); replyOk(id, {{"magnification", qint64(v)}}); });
    } else if (name == QLatin1String("set_defocus")) {
        if (!inRange("um", -20, 20, &v)) { replyError(id, QStringLiteral("um must be -20..20")); return; }
        later(200, [this, id, v] { m_state.insert("defocus_um", v); publishState(); replyOk(id, {{"defocus_um", v}}); });
    } else if (name == QLatin1String("set_spot_size")) {
        if (!inRange("value", 1, 11, &v)) { replyError(id, QStringLiteral("value must be 1-11")); return; }
        later(100, [this, id, v] { m_state.insert("spot_size", int(v)); publishState(); replyOk(id, {{"spot_size", int(v)}}); });
    } else if (name == QLatin1String("column_valves") || name == QLatin1String("beam_blank")) {
        const char *key = name == QLatin1String("column_valves") ? "open" : "blanked";
        if (!a.value(QLatin1String(key)).isBool()) { replyError(id, QStringLiteral("%1 must be true or false").arg(QLatin1String(key))); return; }
        const bool b = a.value(QLatin1String(key)).toBool();
        const QString field = name == QLatin1String("column_valves") ? QStringLiteral("column_valves_open") : QStringLiteral("beam_blanked");
        later(500, [this, id, b, field] { m_state.insert(field, b); publishState(); replyOk(id, {{field, b}}); });
    } else if (name == QLatin1String("move_stage")) {
        if (busy) { replyError(id, QStringLiteral("busy: %1 in progress").arg(m_actionKind)); return; }
        const QJsonObject from = m_state.value("stage").toObject();
        QJsonObject to = from;
        const QList<std::tuple<const char *, double, double>> axes{{"x_um", -1000, 1000}, {"y_um", -1000, 1000}, {"z_um", -300, 300}, {"alpha_deg", -70, 70}};
        for (const auto &[k, lo, hi] : axes)
            if (a.contains(QLatin1String(k))) {
                if (!inRange(k, lo, hi, &v)) { replyError(id, QStringLiteral("%1 must be %2..%3").arg(QLatin1String(k)).arg(lo).arg(hi)); return; }
                to.insert(QLatin1String(k), v);
            }
        double secs = 0.2;
        for (const char *k : {"x_um", "y_um", "z_um"})
            secs = std::max(secs, std::abs(to.value(QLatin1String(k)).toDouble() - from.value(QLatin1String(k)).toDouble()) / 50.0);
        secs = std::max(secs, std::abs(to.value("alpha_deg").toDouble() - from.value("alpha_deg").toDouble()) / 5.0);
        m_actionId = id; m_actionKind = QStringLiteral("move"); m_from = from; m_to = to;
        m_actionStart = nowMs(); m_actionMs = qint64(secs * 1000);
        m_state.insert("busy", true);
        publishState();
        m_action.start(500);
    } else if (name == QLatin1String("acquire_image")) {
        if (busy) { replyError(id, QStringLiteral("busy: %1 in progress").arg(m_actionKind)); return; }
        if (!inRange("exposure_s", 0.1, 60, &v)) { replyError(id, QStringLiteral("exposure_s must be 0.1-60")); return; }
        if (!m_state.value("column_valves_open").toBool()) { replyError(id, QStringLiteral("column valves are closed")); return; }
        m_actionId = id; m_actionKind = QStringLiteral("expose"); m_to = {{"exposure_s", v}};
        m_actionStart = nowMs(); m_actionMs = qint64(v * 1000);
        m_state.insert("busy", true);
        event(QStringLiteral("exposure"), {{"fraction", 0.0}, {"started", true}}, id);
        m_action.start(500);
    } else if (name == QLatin1String("abort")) {
        if (!busy) { replyOk(id, {{"aborted", QJsonValue()}}); return; }
        const QString what = m_actionId;
        finishAction(true);
        replyOk(id, {{"aborted", what}});
    } else if (name == QLatin1String("beam_shift")) {
        double dx = 0, dy = 0;
        if (!inRange("dx_px", -500, 500, &dx) || !inRange("dy_px", -500, 500, &dy)) { replyError(id, QStringLiteral("dx_px and dy_px must be -500..500")); return; }
        later(250, [this, id, dx, dy] {
            m_beamX += dx;
            m_beamY += dy;
            m_afterMove = id;
            m_state.insert("beam_shift_px", QJsonObject{{"x", m_beamX}, {"y", m_beamY}});
            publishState();
            replyOk(id, {{"beam_shift_px", m_state.value("beam_shift_px")}});
        });
    } else if (name == QLatin1String("fail")) {
        replyError(id, a.value("message").toString(QStringLiteral("simulated failure")));
    } else {
        replyError(id, QStringLiteral("unknown command %1").arg(name));
    }
}

}

namespace nucleo {

void SimulatedTem::setProfile(const VideoProfile &p)
{
    if (p.maxFps <= 0) { m_frames.stop(); return; }
    m_frames.start(1000 / p.maxFps);
}

void SimulatedTem::sendFrame()
{
    if (!m_online) return;
    // A soft-edged bright disc (radius 110 px) on a dark, noisy screen, 12 bits in little-endian 16-bit words.
    constexpr int W = 1024, H = 1024, R = 110, bg = 180, peak = 2800;
    const double cx = W / 2.0 + m_beamX, cy = H / 2.0 + m_beamY;
    QByteArray img(W * H * 2, Qt::Uninitialized);
    auto *px = reinterpret_cast<uchar *>(img.data());
    for (int y = 0; y < H; ++y) {
        const double dy2 = (y - cy) * (y - cy);
        for (int x = 0; x < W; ++x) {
            const double d = std::sqrt((x - cx) * (x - cx) + dy2);
            m_noise = m_noise * 1664525u + 1013904223u;
            const int noise = int((m_noise >> 24) % 41) - 20;
            const double edge = 1.0 / (1.0 + std::exp((d - R) / 4.0));
            const int v = std::clamp(int(bg + (peak - bg) * edge) + noise, 0, 4095);
            qToLittleEndian<quint16>(quint16(v), px + 2 * (qint64(y) * W + x));
        }
    }
    QJsonObject h{{"seq", ++m_frameSeq}, {"time", isoNow()}, {"encoding", "raw"}, {"width", W}, {"height", H}, {"bits", 12}, {"stride", W * 2},
                  {"offset", 0}, {"exposure_ms", 100}, {"binning", 1}, {"area", QJsonObject{{"x", 0}, {"y", 0}, {"w", W}, {"h", H}}},
                  {"centroid", QJsonObject{{"x", cx}, {"y", cy}, {"radius", R}, {"peak", peak}}},
                  {"screen_centre", QJsonObject{{"x", 0.5}, {"y", 0.5}}}, {"calibration_id", "sim-1"}, {"dropped", 0},
                  {"state", QJsonObject{{"magnification", m_state.value("magnification")}, {"spot_size", m_state.value("spot_size")},
                                        {"beam_shift", QJsonObject{{"x", m_beamX * 1e-9}, {"y", m_beamY * 1e-9}}},
                                        {"screen_inserted", true}, {"column_valves_open", m_state.value("column_valves_open")}}}};
    if (!m_afterMove.isEmpty()) { h.insert("after_move", m_afterMove); m_afterMove.clear(); }
    const QByteArray header = QJsonDocument(h).toJson(QJsonDocument::Compact);
    QByteArray payload(4, Qt::Uninitialized);
    qToLittleEndian<quint32>(quint32(header.size()), payload.data());
    payload += header;
    payload += img;
    const InstrumentResult r = m_inst->addFrame(payload, QStringLiteral("internal"));
    if (!r.ok()) qWarning().noquote() << "simulator frame refused:" << r.message;
}

QJsonObject SimulatedTem::startAiLoop(const QJsonObject &config, int *http, QString *error)
{
    if (!m_loopSession.isEmpty()) { *http = 409; *error = QStringLiteral("an AI loop is running (session %1)").arg(m_loopSession); return {}; }
    m_loopMaxTurns = std::clamp(config.value("max_turns").toInt(10), 1, 100);
    m_loopThink = config.value("think").toBool();
    m_loopTurns = {};
    const QJsonObject open{{"skill", config.value("skill").toString(QStringLiteral("beam-centre"))},
                           {"mode", config.value("mode").toString(QStringLiteral("loop"))},
                           {"operator", config.value("operator").toString(QStringLiteral("simulator"))}};
    m_loopSession = QStringLiteral("(opening)");
    const QJsonObject start{{"x", m_beamX}, {"y", m_beamY}};
    m_inst->aiOpen(open, QStringLiteral("internal"), [this, start](const InstrumentResult &r) {
        if (!r.ok()) {
            m_loopSession.clear();
            event(QStringLiteral("sim_ai_loop"), {{"error", r.message}, {"http", r.http}, {"code", r.code}});
            return;
        }
        m_loopSession = r.body.value("session").toString();
        event(QStringLiteral("sim_ai_loop"), {{"session", m_loopSession}, {"started", true}, {"beam_offset_px", start}, {"answer", r.body}});
        loopTurn(1, {});
    });
    *http = 202;
    return {{"started", true}, {"beam_offset_px", start}};
}

void SimulatedTem::loopTurn(int turn, const QJsonObject &lastAction)
{
    QJsonObject body{{"session", m_loopSession}, {"turn", turn}, {"frame", "next"}, {"think", m_loopThink}};
    if (!lastAction.isEmpty()) body.insert("last_action", lastAction);
    const InstrumentResult r = m_inst->aiTurn(body, QStringLiteral("internal"));
    if (!r.ok()) endLoop(QStringLiteral("turn %1 refused: %2").arg(turn).arg(r.message), QStringLiteral("stopped"));
}

void SimulatedTem::endLoop(const QString &reason, const QString &close)
{
    if (m_loopSession.isEmpty()) return;
    const QString session = m_loopSession;
    m_loopSession.clear();
    if (!close.isEmpty()) m_inst->aiClose({{"session", session}, {"reason", close}}, QStringLiteral("internal"));
    event(QStringLiteral("sim_ai_loop"), {{"session", session}, {"ended", true}, {"reason", reason}, {"turns", m_loopTurns},
                                          {"beam_offset_px", QJsonObject{{"x", m_beamX}, {"y", m_beamY}}},
                                          {"distance_px", std::sqrt(m_beamX * m_beamX + m_beamY * m_beamY)}});
}

void SimulatedTem::aiMessage(const QJsonObject &msg)
{
    const QString session = msg.value("session").toString();
    if (session != m_loopSession) return;
    if (msg.value("type").toString() == QLatin1String("ai_ended")) { endLoop(QStringLiteral("ended by Nucleo: ") + msg.value("reason").toString(), {}); return; }
    const int turn = msg.value("turn").toInt();
    const QJsonObject result = msg.value("result").toObject();
    const QJsonObject action = result.value("action").toObject();
    m_loopTurns.append(QJsonObject{{"turn", turn}, {"frames", msg.value("frames")}, {"action", action}, {"done", result.value("done")},
                                   {"stop_reason", result.value("stop_reason")}, {"confidence", result.value("confidence")},
                                   {"times_ms", msg.value("times_ms")}, {"error", msg.value("error")},
                                   {"beam_offset_px", QJsonObject{{"x", m_beamX}, {"y", m_beamY}}}});
    if (msg.contains("error")) { endLoop(QStringLiteral("turn %1 failed: %2").arg(turn).arg(msg.value("error").toObject().value("message").toString()), QStringLiteral("stopped")); return; }
    if (result.value("done").toBool()) { endLoop(QStringLiteral("done"), QStringLiteral("done")); return; }
    if (!result.value("stop_reason").isNull() && !result.value("stop_reason").toString().isEmpty()) {
        endLoop(QStringLiteral("stop_reason ") + result.value("stop_reason").toString(), QStringLiteral("stopped"));
        return;
    }
    if (turn >= m_loopMaxTurns) { endLoop(QStringLiteral("max_turns"), QStringLiteral("stopped")); return; }
    // The simulated TemControl applies a beam shift within its own limit (at most 300 px a step), as TemControl would.
    if (action.value("type").toString() == QLatin1String("beam_shift")) {
        const double dx = action.value("dx").toDouble(), dy = action.value("dy").toDouble();
        const QString moveId = QStringLiteral("sim-move-%1-%2").arg(session).arg(turn);
        QJsonObject last{{"turn", turn}, {"move_id", moveId}, {"type", "beam_shift"}, {"dx", dx}, {"dy", dy}, {"units", "px"}};
        if (std::hypot(dx, dy) > 300) {
            last.insert("applied", false);
            last.insert("refused", "step over 300 px");
            last.remove("move_id");
            loopTurn(turn + 1, last);
            return;
        }
        QTimer::singleShot(250, this, [this, dx, dy, moveId, last, turn] {
            m_beamX += dx;
            m_beamY += dy;
            m_afterMove = moveId;
            m_state.insert("beam_shift_px", QJsonObject{{"x", m_beamX}, {"y", m_beamY}});
            QJsonObject l = last;
            l.insert("applied", true);
            l.insert("refused", QJsonValue());
            loopTurn(turn + 1, l);
        });
        return;
    }
    loopTurn(turn + 1, {{"turn", turn}, {"type", action.value("type").toString(QStringLiteral("none"))}, {"applied", false}, {"refused", QJsonValue()}});
}

}
