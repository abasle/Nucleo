#include "ImagePreview.h"

#include <QBuffer>
#include <QImageReader>
#include <algorithm>
#include <vector>

namespace nucleo {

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

bool previewJpeg(const QByteArray &bytes, int max, QByteArray *out, QString *error)
{
    QBuffer in;
    in.setData(bytes);
    in.open(QIODevice::ReadOnly);
    QImageReader::setAllocationLimit(2048);
    QImageReader reader(&in);
    reader.setDecideFormatFromContent(true);
    const QSize full = reader.size();
    if (full.isValid() && reader.format() == "jpeg" && std::max(full.width(), full.height()) > max)
        reader.setScaledSize(full.scaled(max, max, Qt::KeepAspectRatio));
    QImage img = reader.read();
    if (img.isNull()) { *error = reader.errorString(); return false; }
    if (img.format() == QImage::Format_Grayscale16) img = stretch16(img);
    else if (img.format() != QImage::Format_Grayscale8) img = img.convertToFormat(QImage::Format_RGB32);
    if (std::max(img.width(), img.height()) > max) img = img.scaled(max, max, Qt::KeepAspectRatio, Qt::SmoothTransformation);
    QBuffer buf(out);
    buf.open(QIODevice::WriteOnly);
    if (!img.save(&buf, "JPEG", 85)) { *error = QStringLiteral("cannot encode a JPEG"); return false; }
    return true;
}

}
