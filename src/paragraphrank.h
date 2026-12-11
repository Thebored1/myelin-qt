#pragma once

#include <QSet>
#include <QVector>

struct ParagraphRank
{
    int index = -1;
    float score = 0.0f;
};

// Cosine similarity over L2-normalised float32 vectors laid out row-major
// (`count` rows of `dim`). Returns the best `topK` rows, highest score first.
// When `allowed` is non-null only those row indices are considered (used to
// restrict a citation search to the current note's sources).
QVector<ParagraphRank> rankVectors(const float *matrix, int count, int dim,
                                   const float *query, int topK,
                                   const QSet<int> *allowed = nullptr);