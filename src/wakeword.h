#pragma once

#include <QString>
#include <QVector>

#include <deque>
#include <memory>
#include <vector>

// Hears one wake phrase in 16 kHz mono audio with openWakeWord's models: a
// melspectrogram model, a shared speech embedding model, and the phrase's own
// classifier (hey_jarvis_v0.1.onnx). It follows openWakeWord's streaming
// pipeline exactly, so the published models score as they do in Python.
class WakeWord {
public:
    // 80 ms: the step every model in the pipeline advances by.
    static constexpr int ChunkSamples = 1280;

    WakeWord();
    ~WakeWord();
    WakeWord(const WakeWord &) = delete;
    WakeWord &operator=(const WakeWord &) = delete;

    // Loads melspectrogram.onnx and embedding_model.onnx from the folder, and
    // the classifier at `model`. On failure, says why in `error`.
    bool load(const QString &folder, const QString &model, QString *error);
    bool loaded() const;

    // Takes any amount of audio and returns the highest score (0 to 1) of the
    // 80 ms steps it completed, or 0 when it completed none.
    float process(const qint16 *samples, int count);

    // Forgets what it heard, so the phrase just detected isn't detected again.
    void reset();

private:
    float step(const float *chunk);

    struct Models;
    std::unique_ptr<Models> m_models;
    std::vector<float> m_pending;         // samples waiting for a whole chunk
    std::vector<float> m_raw;             // the last chunk plus the overlap the mel model needs
    std::deque<std::vector<float>> m_mel; // 32 values per frame
    std::deque<std::vector<float>> m_features; // 96 values per embedding
    int m_steps = 0;
};
