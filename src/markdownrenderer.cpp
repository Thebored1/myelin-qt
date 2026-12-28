#include "markdownrenderer.h"
#include "theme.h"

#include <md4c-html.h>
#include <md4c.h>

#include <QByteArray>
#include <QRegularExpression>

namespace {
void collectHtml(const MD_CHAR *data, MD_SIZE size, void *userData)
{
    auto *output = static_cast<QString *>(userData);
    output->append(QString::fromUtf8(data, static_cast<qsizetype>(size)));
}
} // namespace

namespace {
QString render(const QString &markdown, unsigned parserFlags)
{
    const QByteArray input = markdown.toUtf8();
    QString output;
    md_html(input.constData(),
            static_cast<MD_SIZE>(input.size()),
            collectHtml,
            &output,
            MD_DIALECT_GITHUB | parserFlags,
            0);

    // md4c emits a bare <table>; give it a visible border in Qt's renderer.
    output.replace(QStringLiteral("<table>"),
                   QStringLiteral("<table border=\"1\" cellspacing=\"0\" cellpadding=\"6\">"));
    return output;
}
} // namespace

QString MarkdownRenderer::toHtml(const QString &markdown)
{
    return render(markdown, 0);
}

QString MarkdownRenderer::toExportHtml(const QString &markdown)
{
    return render(markdown, MD_FLAG_NOHTML);
}

QString MarkdownRenderer::toQtHtml(const QString &markdown)
{
    QString html = toHtml(markdown);
    // Tables fill the editor width and wrap their cells instead of growing
    // wider than the window.
    html.replace(QStringLiteral("<table border=\"1\""), QStringLiteral("<table width=\"100%\" border=\"1\""));
    if (html.contains(QLatin1String("<del>"))) {
        html.replace(QLatin1String("<del>"), QLatin1String("<s>"));
        html.replace(QLatin1String("</del>"), QLatin1String("</s>"));
    }
    if (html.contains(QLatin1String("<h"))) {
        // Headings read by size, not weight: regular weight on the <hN>
        // itself, so **bold** inside a heading stays bold.
        static const QRegularExpression heading(QStringLiteral("<h([1-6])(?=[\\s>])"));
        html.replace(heading, QStringLiteral("<h\\1 style=\"font-weight:400\""));
    }
    if (html.contains(QLatin1String("<code>"))) {
        // Inline code in the bundled code face, a little smaller than the body.
        static const QString code = QStringLiteral("<code style=\"font-family:'%1';font-size:small\">").arg(Theme::CodeFamily);
        html.replace(QLatin1String("<code>"), code);
    }
    if (html.contains(QLatin1String("<img"))) {
        static const QRegularExpression image(QStringLiteral("<img[^>]*\\balt=\"([^\"]*)\"[^>]*>"));
        html.replace(image, QStringLiteral("<span style=\"color:#7c7c82\">[image: \\1]</span>"));
    }
    return html;
}
