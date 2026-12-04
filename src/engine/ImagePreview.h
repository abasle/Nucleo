#pragma once
#include <QByteArray>
#include <QImage>
#include <QString>

namespace nucleo {

// A 16-bit greyscale image as 8 bits, stretched from its 2nd to its 98th percentile (training-store.md §4.2).
QImage stretch16(const QImage &in);
// An image's bytes as a JPEG preview whose longer side is at most max (256, 512, 1024 or 2048; quality 85).
// 16-bit greyscale is stretched as above. Used for app file roots (?max=, docs/ui-screens.md §5.4).
bool previewJpeg(const QByteArray &bytes, int max, QByteArray *out, QString *error);

}
