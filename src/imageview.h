#pragma once

#include <QAbstractScrollArea>
#include <QColor>
#include <QImage>
#include <QRectF>
#include <QString>
#include <QVector>

// Standalone image reader (PNG/JPEG/WebP/TIFF/...). Images are first-class
// media: the original image is shown and OCR word boxes can be highlighted as
// search hits without modifying the image.
class ImageSourceView : public QAbstractScrollArea
{
    Q_OBJECT
public:
    explicit ImageSourceView(QWidget *parent = nullptr);

    void setImage(const QImage &image);
    const QImage &image() const { return m_image; }
    void clear();
    void setMessage(const QString &message);

    void setHighlights(const QVector<QRectF> &imageBoxes, const QColor &color);
    void clearHighlights();

    QRectF imageRect() const;
    QSize imageSize() const { return m_image.size(); }

protected:
    void paintEvent(QPaintEvent *event) override;
    void resizeEvent(QResizeEvent *event) override;
    void wheelEvent(QWheelEvent *event) override;

private:
    QImage m_image;
    QString m_message;
    QVector<QRectF> m_highlights;
    QColor m_highlightColor;
    qreal m_zoom = 1.0;
};
