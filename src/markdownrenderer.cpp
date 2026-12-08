#include "markdownrenderer.h"

#include <md4c-html.h>
#include <md4c.h>

#include <QByteArray>

namespace {
void collectHtml(const MD_CHAR *data, MD_SIZE size, void *userData)
{
    auto *output = static_cast<QString *>(userData);
    output->append(QString::fromUtf8(data, static_cast<qsizetype>(size)));
}
} // namespace

QString MarkdownRenderer::toHtml(const QString &markdown)
{
    const QByteArray input = markdown.toUtf8();
    QString output;
    md_html(input.constData(),
            static_cast<MD_SIZE>(input.size()),
            collectHtml,
            &output,
            MD_DIALECT_GITHUB,
            0);

    // md4c emits a bare <table>; give it a visible border in Qt's renderer.
    output.replace(QStringLiteral("<table>"),
                   QStringLiteral("<table border=\"1\" cellspacing=\"0\" cellpadding=\"6\">"));
    return output;
}