// Render the approved vector into antialiased, native-size application assets.
#include <QCoreApplication>
#include <QImage>
#include <QPainter>
#include <QSvgRenderer>
#include <QTextStream>

int main(int argc, char** argv) {
    QCoreApplication app(argc, argv);
    const auto arguments = app.arguments();
    if (arguments.size() != 4) {
        QTextStream(stderr) << "Usage: stsync_icon_renderer source.svg output.png size\n";
        return 1;
    }
    bool validSize = false;
    const int size = arguments.at(3).toInt(&validSize);
    QSvgRenderer renderer(arguments.at(1));
    if (!validSize || size < 1 || size > 1024 || !renderer.isValid()) {
        QTextStream(stderr) << "Invalid SVG or size (1..1024)\n";
        return 2;
    }
    QImage image(size * 4, size * 4, QImage::Format_ARGB32_Premultiplied);
    image.fill(Qt::transparent);
    {
        QPainter painter(&image);
        painter.setRenderHint(QPainter::Antialiasing);
        renderer.render(&painter);
    }
    const auto output = image.scaled(size, size, Qt::IgnoreAspectRatio, Qt::SmoothTransformation)
                           .convertToFormat(QImage::Format_RGBA8888);
    if (!output.save(arguments.at(2), "PNG")) {
        QTextStream(stderr) << "Cannot save PNG\n";
        return 3;
    }
    return 0;
}
