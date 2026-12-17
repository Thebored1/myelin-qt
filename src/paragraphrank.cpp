#include "paragraphrank.h"

#include <algorithm>
#include <queue>

namespace {
struct Candidate
{
    int index = 0;
    float score = 0.0f;
};

// Min-heap by score so the lowest-scoring kept candidate is on top. Ties
// prefer the lower row index for deterministic output.
struct WorseFirst
{
    bool operator()(const Candidate &a, const Candidate &b) const
    {
        if (a.score != b.score) return a.score < b.score;
        return a.index > b.index;
    }
};
} // namespace

QVector<ParagraphRank> rankVectors(const float *matrix, int count, int dim,
                                   const float *query, int topK,
                                   const QSet<int> *allowed)
{
    QVector<ParagraphRank> best;
    if (!matrix || !query || count <= 0 || dim <= 0 || topK <= 0) {
        return best;
    }
    std::priority_queue<Candidate, std::vector<Candidate>, WorseFirst> heap;
    for (int row = 0; row < count; ++row) {
        if (allowed && !allowed->contains(row)) {
            continue;
        }
        const float *vector = matrix + static_cast<qsizetype>(row) * dim;
        float score = 0.0f;
        int i = 0;
        for (; i + 3 < dim; i += 4) {
            score += vector[i] * query[i]
                + vector[i + 1] * query[i + 1]
                + vector[i + 2] * query[i + 2]
                + vector[i + 3] * query[i + 3];
        }
        for (; i < dim; ++i) score += vector[i] * query[i];
        if (int(heap.size()) < topK) {
            heap.push({row, score});
        } else if (score > heap.top().score) {
            heap.pop();
            heap.push({row, score});
        }
    }
    best.reserve(int(heap.size()));
    while (!heap.empty()) {
        const Candidate c = heap.top();
        heap.pop();
        best.append({c.index, c.score});
    }
    std::sort(best.begin(), best.end(), [](const ParagraphRank &a, const ParagraphRank &b) {
        if (a.score != b.score) return a.score > b.score;
        return a.index < b.index;
    });
    return best;
}
