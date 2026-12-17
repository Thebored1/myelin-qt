#include "paragraphrank.h"

#include <algorithm>
#include <queue>

#if defined(__x86_64__) && (defined(__GNUC__) || defined(__clang__))
#define MYELIN_X86_SIMD 1
#include <immintrin.h>
#endif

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

namespace {

float dotScalar(const float *a, const float *b, int n)
{
    float score = 0.0f;
    int i = 0;
    for (; i + 3 < n; i += 4) {
        score += a[i] * b[i] + a[i + 1] * b[i + 1]
            + a[i + 2] * b[i + 2] + a[i + 3] * b[i + 3];
    }
    for (; i < n; ++i) score += a[i] * b[i];
    return score;
}

#if defined(MYELIN_X86_SIMD)
__attribute__((target("avx2,fma")))
float dotAvx2(const float *a, const float *b, int n)
{
    __m256 sum = _mm256_setzero_ps();
    int i = 0;
    for (; i + 7 < n; i += 8) {
        const __m256 va = _mm256_loadu_ps(a + i);
        const __m256 vb = _mm256_loadu_ps(b + i);
        sum = _mm256_fmadd_ps(va, vb, sum);
    }
    __m128 low = _mm256_castps256_ps128(sum);
    __m128 high = _mm256_extractf128_ps(sum, 1);
    __m128 total = _mm_add_ps(low, high);
    total = _mm_hadd_ps(total, total);
    total = _mm_hadd_ps(total, total);
    float score = _mm_cvtss_f32(total);
    for (; i < n; ++i) score += a[i] * b[i];
    return score;
}

bool haveAvx2()
{
    static const bool available = [] {
        __builtin_cpu_init();
        return __builtin_cpu_supports("avx2") && __builtin_cpu_supports("fma");
    }();
    return available;
}
#endif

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
#if defined(MYELIN_X86_SIMD)
        const float score = haveAvx2() ? dotAvx2(vector, query, dim)
                                       : dotScalar(vector, query, dim);
#else
        const float score = dotScalar(vector, query, dim);
#endif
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
