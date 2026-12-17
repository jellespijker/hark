#include "wakeword.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>

#include <onnxruntime_cxx_api.h>

#include <algorithm>

namespace {

// openWakeWord's constants: the mel model needs three 10 ms hops of audio
// before each chunk, the embedding model looks at 76 mel frames, and steps by 8.
constexpr int MelOverlap = 160 * 3;
constexpr int MelBands = 32;
constexpr int EmbeddingFrames = 76;
constexpr int EmbeddingSize = 96;

Ort::Env &environment() {
    static Ort::Env env(ORT_LOGGING_LEVEL_ERROR, "hark");
    return env;
}

std::unique_ptr<Ort::Session> open(const QString &path) {
    Ort::SessionOptions options;
    // The models are tiny; one thread each keeps a listening app from waking
    // every core 12 times a second.
    options.SetIntraOpNumThreads(1);
    options.SetInterOpNumThreads(1);
    const QByteArray file = QFile::encodeName(path);
    return std::make_unique<Ort::Session>(environment(), file.constData(), options);
}

std::string inputName(Ort::Session &session) {
    Ort::AllocatorWithDefaultOptions allocator;
    return session.GetInputNameAllocated(0, allocator).get();
}

std::string outputName(Ort::Session &session) {
    Ort::AllocatorWithDefaultOptions allocator;
    return session.GetOutputNameAllocated(0, allocator).get();
}

} // namespace

struct WakeWord::Models {
    std::unique_ptr<Ort::Session> mel, embedding, classifier;
    std::string melIn, melOut, embeddingIn, embeddingOut, classifierIn, classifierOut;
    int window = 16; // embeddings the classifier reads
    Ort::MemoryInfo memory = Ort::MemoryInfo::CreateCpu(OrtArenaAllocator, OrtMemTypeDefault);

    std::vector<float> run(Ort::Session &session, const std::string &in, const std::string &out,
                           std::vector<float> &input, const std::vector<int64_t> &shape) {
        Ort::Value tensor = Ort::Value::CreateTensor<float>(memory, input.data(), input.size(), shape.data(),
                                                            shape.size());
        const char *inputs[] = {in.c_str()};
        const char *outputs[] = {out.c_str()};
        auto result = session.Run(Ort::RunOptions{nullptr}, inputs, &tensor, 1, outputs, 1);
        const float *data = result[0].GetTensorData<float>();
        return {data, data + result[0].GetTensorTypeAndShapeInfo().GetElementCount()};
    }
};

WakeWord::WakeWord() = default;
WakeWord::~WakeWord() = default;

bool WakeWord::load(const QString &folder, const QString &model, QString *error) {
    m_models.reset();
    for (const QString &path : {QDir(folder).filePath("melspectrogram.onnx"),
                                QDir(folder).filePath("embedding_model.onnx"), model}) {
        if (!QFileInfo::exists(path)) {
            *error = QFileInfo(path).fileName();
            return false;
        }
    }
    try {
        auto models = std::make_unique<Models>();
        models->mel = open(QDir(folder).filePath("melspectrogram.onnx"));
        models->embedding = open(QDir(folder).filePath("embedding_model.onnx"));
        models->classifier = open(model);
        models->melIn = inputName(*models->mel);
        models->melOut = outputName(*models->mel);
        models->embeddingIn = inputName(*models->embedding);
        models->embeddingOut = outputName(*models->embedding);
        models->classifierIn = inputName(*models->classifier);
        models->classifierOut = outputName(*models->classifier);
        const auto shape = models->classifier->GetInputTypeInfo(0).GetTensorTypeAndShapeInfo().GetShape();
        if (shape.size() == 3 && shape[1] > 0)
            models->window = int(shape[1]);
        m_models = std::move(models);
    } catch (const Ort::Exception &e) {
        *error = QString::fromUtf8(e.what());
        return false;
    }
    reset();
    return true;
}

bool WakeWord::loaded() const {
    return m_models != nullptr;
}

void WakeWord::reset() {
    m_pending.clear();
    m_raw.assign(ChunkSamples + MelOverlap, 0.0f);
    // openWakeWord starts its mel buffer as ones, so the first embeddings
    // are of a quiet room rather than of nothing.
    m_mel.assign(EmbeddingFrames, std::vector<float>(MelBands, 1.0f));
    m_features.clear();
    m_steps = 0;
}

float WakeWord::process(const qint16 *samples, int count) {
    if (!m_models)
        return 0.0f;
    float best = 0.0f;
    // The models take the int16 values as they are, as floats, unscaled.
    m_pending.insert(m_pending.end(), samples, samples + count);
    size_t used = 0;
    while (m_pending.size() - used >= size_t(ChunkSamples)) {
        best = std::max(best, step(m_pending.data() + used));
        used += ChunkSamples;
    }
    m_pending.erase(m_pending.begin(), m_pending.begin() + qsizetype(used));
    return best;
}

float WakeWord::step(const float *chunk) {
    try {
        std::move(m_raw.begin() + ChunkSamples, m_raw.end(), m_raw.begin());
        std::copy(chunk, chunk + ChunkSamples, m_raw.end() - ChunkSamples);

        std::vector<float> audio = m_raw;
        const std::vector<float> mel = m_models->run(*m_models->mel, m_models->melIn, m_models->melOut, audio,
                                                     {1, int64_t(audio.size())});
        for (size_t frame = 0; frame + MelBands <= mel.size(); frame += MelBands) {
            std::vector<float> bands(mel.begin() + qsizetype(frame), mel.begin() + qsizetype(frame + MelBands));
            // The scaling openWakeWord applies to match its training data.
            for (float &value : bands)
                value = value / 10.0f + 2.0f;
            m_mel.push_back(std::move(bands));
        }
        while (m_mel.size() > size_t(EmbeddingFrames))
            m_mel.pop_front();

        std::vector<float> window;
        window.reserve(EmbeddingFrames * MelBands);
        for (const auto &frame : m_mel)
            window.insert(window.end(), frame.begin(), frame.end());
        std::vector<float> feature = m_models->run(*m_models->embedding, m_models->embeddingIn,
                                                   m_models->embeddingOut, window,
                                                   {1, EmbeddingFrames, MelBands, 1});
        feature.resize(EmbeddingSize);
        m_features.push_back(std::move(feature));
        while (m_features.size() > size_t(m_models->window))
            m_features.pop_front();

        // openWakeWord ignores its first five predictions, made while the
        // buffers still hold the start-up silence.
        if (++m_steps <= 5 || m_features.size() < size_t(m_models->window))
            return 0.0f;
        std::vector<float> features;
        features.reserve(m_models->window * EmbeddingSize);
        for (const auto &f : m_features)
            features.insert(features.end(), f.begin(), f.end());
        const std::vector<float> score = m_models->run(*m_models->classifier, m_models->classifierIn,
                                                       m_models->classifierOut, features,
                                                       {1, m_models->window, EmbeddingSize});
        return score.empty() ? 0.0f : score.front();
    } catch (const Ort::Exception &) {
        return 0.0f;
    }
}
