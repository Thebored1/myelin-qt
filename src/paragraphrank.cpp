#include "paragraphrank.h"

#include <algorithm>

QVector<ParagraphRank> rankVectors(const float *matrix, int count, int dim,
                                   const float *query, int topK,
                                   const QSet<int> *allowed)
{
    QVector<ParagraphRank> best;
    if (!matrix || !query || count <= 0 || dim <= 0 || topK <= 0) {
        return best;
    }
    best.reserve(topK);
    for (int row = 0; row < count; ++row) {
        if (allowed && !allowed->contains(row)) {
            continue;
        }
        const float *vector = matrix + static_cast<qsizetype>(row) * dim;
        float score = 0.0f;
        for (int i = 0; i < dim; ++i) {
            score += vector[i] * query[i];
        }
        if (best.size() < topK) {
            best.append({row, score});
            std::sort(best.begin(), best.end(),
                      [](const ParagraphRank &a, const ParagraphRank &b) { return a.score > b.score; });
        } else if (score > best.last().score) {
            best.last() = {row, score};
            std::sort(best.begin(), best.end(),
                      [](const ParagraphRank &a, const ParagraphRank &b) { return a.score > b.score; });
        }
    }
    return best;
}