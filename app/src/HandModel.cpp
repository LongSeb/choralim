// SPDX-License-Identifier: GPL-3.0-or-later
#include "HandModel.h"

#include <onnxruntime_cxx_api.h>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <functional>
#include <stdexcept>

namespace choralim::app {
namespace {
using Point = HandPoint;
Point operator+(Point a, Point b) { return {a.x + b.x, a.y + b.y}; }
Point operator-(Point a, Point b) { return {a.x - b.x, a.y - b.y}; }
Point operator*(Point a, float scale) { return {a.x * scale, a.y * scale}; }
float dot(Point a, Point b) { return a.x * b.x + a.y * b.y; }
float length(Point a) { return std::sqrt(dot(a, a)); }
Point unit(Point v) { return v * (1.0f / std::max(0.001f, length(v))); }

struct Crop {
    Point centre;
    float side;
    Point right{1, 0};

    Point down() const { return {-right.y, right.x}; }
    Point fromLocal(float x, float y) const { return centre + right * x + down() * y; }
};

struct Image {
    const std::uint8_t* pixels;
    int width, height, stride;

    // Rotate and resample directly into RGB NHWC. Pad only at the actual
    // frame edge, so wrists outside a thin neck ROI remain available.
    void sample(const Crop& crop, int dim, float* dst) const
    {
        const auto step = crop.side / static_cast<float>(dim);
        const auto dx = crop.right * step;
        const auto dy = crop.down() * step;
        const auto offset = (step - crop.side) * 0.5f;
        const auto start = crop.fromLocal(offset, offset) - Point{0.5f, 0.5f};
        for (int row = 0; row < dim; ++row) {
            auto p = start + dy * static_cast<float>(row);
            for (int col = 0; col < dim; ++col, p = p + dx, dst += 3) {
                if (!(p.x >= 0 && p.x < static_cast<float>(width - 1) &&
                      p.y >= 0 && p.y < static_cast<float>(height - 1))) {
                    dst[0] = dst[1] = dst[2] = 0;
                    continue;
                }
                const int x = static_cast<int>(p.x), y = static_cast<int>(p.y);
                const float u = p.x - static_cast<float>(x), v = p.y - static_cast<float>(y);
                const auto* a = pixels + static_cast<std::ptrdiff_t>(y) * stride + x * 4;
                const auto* b = a + stride;
                for (int ch = 0; ch < 3; ++ch) {
                    const float top = a[ch] + u * (a[ch + 4] - a[ch]);
                    const float bottom = b[ch] + u * (b[ch + 4] - b[ch]);
                    dst[2 - ch] = (top + v * (bottom - top)) * (1.0f / 255.0f);
                }
            }
        }
    }
};

Ort::SessionOptions workerOptions()
{
    Ort::SessionOptions options;
    options.SetIntraOpNumThreads(1);
    options.SetInterOpNumThreads(1);
    options.AddConfigEntry("session.intra_op.allow_spinning", "0");
    return options;
}

struct Network {
    Ort::Session session;
    std::array<std::int64_t, 4> shape;
    std::vector<float> input;
    Ort::MemoryInfo memory = Ort::MemoryInfo::CreateCpu(OrtArenaAllocator, OrtMemTypeDefault);
    Ort::Value tensor;

    Network(Ort::Env& env, const std::filesystem::path& file, int dim)
        : session(env, file.c_str(), workerOptions()), shape{1, dim, dim, 3},
          input(static_cast<std::size_t>(dim * dim * 3)),
          tensor(Ort::Value::CreateTensor<float>(memory, input.data(), input.size(), shape.data(), shape.size()))
    {}

    std::vector<Ort::Value> run(Image image, const Crop& crop)
    {
        image.sample(crop, static_cast<int>(shape[1]), input.data());
        const char* names[] = {"input_1"};
        const char* outputs[] = {"Identity", "Identity_1"};
        return session.Run(Ort::RunOptions{}, names, &tensor, 1, outputs, 2);
    }
};

const float* values(const Ort::Value& tensor, std::size_t count)
{
    const auto info = tensor.GetTensorTypeAndShapeInfo();
    if (info.GetElementType() != ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT || info.GetElementCount() != count)
        throw std::runtime_error("Incompatible MediaPipe model outputs.");
    return tensor.GetTensorData<float>();
}

// The local vertical axis follows the metacarpals, even when the guitar
// neck runs diagonally or the player has rotated a phone recording.
template<std::size_t N>
Crop fit(const std::array<Point, N>& points, Point up, float scale, float shift)
{
    Crop crop{points[0], 0, {-up.y, up.x}};
    float left = 0, right = 0, top = 0, bottom = 0;
    for (const auto p : points) {
        const float x = dot(p - crop.centre, crop.right);
        const float y = dot(p - crop.centre, crop.down());
        left = std::min(left, x);
        right = std::max(right, x);
        top = std::min(top, y);
        bottom = std::max(bottom, y);
    }
    crop.centre = crop.fromLocal((left + right) * 0.5f, (top + bottom) * 0.5f - shift * (bottom - top));
    crop.side = scale * std::max(right - left, bottom - top);
    return crop;
}

struct Palm {
    Point centre;
    float width;
    float score;
    std::array<Point, 7> joints;
};

std::vector<Crop> palms(Network& detector, Image image, const Crop& roi)
{
    const auto output = detector.run(image, roi);
    const auto* boxes = values(output[0], 2016 * 18);
    const auto* logits = values(output[1], 2016);
    std::vector<Palm> candidates;
    const float scale = roi.side / 192.0f;
    // BlazePalm uses two anchors per stride-8 cell, six per stride-16
    // cell. All positions are offsets in detector pixels from the centre.
    for (int i = 0; i < 2016; ++i) {
        if (!(logits[i] > -0.65f))
            continue;
        const auto* box = boxes + 18 * i;
        const bool fine = i < 1152;
        const int cell = fine ? i / 2 : (i - 1152) / 6;
        const int n = fine ? 24 : 12;
        const float step = fine ? 8.0f : 16.0f;
        const auto x = (static_cast<float>(cell % n) + 0.5f) * step - 96.0f;
        const auto y = (static_cast<float>(cell / n) + 0.5f) * step - 96.0f;
        auto decode = [&](int j) { return roi.fromLocal((x + box[j]) * scale, (y + box[j+1]) * scale); };
        Palm palm{decode(0), box[2] * scale, 1.0f / (1.0f + std::exp(-logits[i])), {}};
        if (!(palm.width >= 6 && palm.width < roi.side))
            continue;
        for (int j = 0; j < 7; ++j)
            palm.joints[static_cast<std::size_t>(j)] = decode(4 + 2*j);
        candidates.push_back(palm);
    }
    std::ranges::sort(candidates, std::greater<>{}, &Palm::score);
    std::vector<Crop> result;
    for (auto& anchor : candidates) {
        if (anchor.score <= 0) continue;
        // Blend neighbouring anchors to avoid jumping between boxes when
        // two detections of the same wrist trade rank.
        std::array<Point, 7> joints{};
        float total = 0;
        for (auto& candidate : candidates) {
            if (candidate.score <= 0 || length(anchor.centre - candidate.centre) > 0.5f * anchor.width)
                continue;
            for (std::size_t j = 0; j < joints.size(); ++j)
                joints[j] = joints[j] + candidate.joints[j] * candidate.score;
            total += candidate.score;
            candidate.score = 0;
        }
        for (auto& p : joints)
            p = p * (1.0f / total);
        const auto up = unit(joints[2] - joints[0]);
        result.push_back(fit(joints, up, 3.0f, 0.4f));
        if (result.size() == 3) break;
    }
    return result;
}

Crop follow(const HandPose& pose)
{
    const auto& p = pose.points;
    const auto up = unit((p[5] + p[9] * 2 + p[13]) * 0.25f - p[0]);
    return fit(p, up, 1.85f, 0.08f);
}

HandPose infer(Network& model, Image image, const Crop& crop)
{
    if (!(crop.side > 20 && crop.side < 3.0f * static_cast<float>(std::max(image.width, image.height)) &&
          length(crop.right) > 0.99f))
        return {};
    const auto output = model.run(image, crop);
    HandPose pose{};
    pose.confidence = values(output[1], 1)[0];
    if (!(pose.confidence >= 0.5f && pose.confidence <= 1.0f))
        return {};
    const auto* landmarks = values(output[0], 63);
    for (auto& p : pose.points) {
        const float x = (landmarks[0] - 112.0f) / 224.0f;
        const float y = (landmarks[1] - 112.0f) / 224.0f;
        if (!(std::abs(x) <= 0.65f && std::abs(y) <= 0.65f)) return {};
        p = crop.fromLocal(x * crop.side, y * crop.side);
        landmarks += 3;
    }
    return pose;
}
} // namespace

struct HandModel::Impl {
    Ort::Env env{ORT_LOGGING_LEVEL_WARNING, "Choralim.hand"};
    Network detector;
    Network landmarks;
    Point neckAxis;
    std::vector<Crop> tracks;
    unsigned frames = 0;

    explicit Impl(const std::filesystem::path& folder)
        : detector(env, folder / "palm_detection_mediapipe_2023feb.onnx", 192),
          landmarks(env, folder / "handpose_estimation_mediapipe_2023feb.onnx", 224)
    {}
};

HandModel::HandModel(const std::filesystem::path& modelFolder)
    : impl_(std::make_unique<Impl>(modelFolder))
{}

HandModel::~HandModel() = default;

void HandModel::setNeckAxis(float dx, float dy) noexcept
{
    impl_->neckAxis = std::isfinite(dx) && std::isfinite(dy) ? unit({dx, dy}) : Point{};
}

void HandModel::reset() noexcept
{
    impl_->tracks.clear();
    impl_->frames = 0;
}

std::vector<HandPose> HandModel::detect(const std::uint8_t* bgra, int width, int height, int rowBytes,
                                        float x0, float y0, float x1, float y1)
{
    return run(bgra, width, height, rowBytes, x0, y0, x1, y1, false);
}

std::vector<HandPose> HandModel::rescan(const std::uint8_t* bgra, int width, int height, int rowBytes,
                                        float x0, float y0, float x1, float y1)
{
    return run(bgra, width, height, rowBytes, x0, y0, x1, y1, true);
}

std::vector<HandPose> HandModel::run(const std::uint8_t* bgra, int width, int height, int rowBytes,
                                    float x0, float y0, float x1, float y1, bool recovery)
{
    if (bgra == nullptr || width < 2 || height < 2 || width > 65536 || height > 65536 || rowBytes < width * 4)
        throw std::invalid_argument("Invalid hand tracking image.");
    const float w = static_cast<float>(width), h = static_cast<float>(height);
    const Point a{std::max(x0, 0.0f) * w, std::max(y0, 0.0f) * h};
    const Point b{std::min(x1, 1.0f) * w, std::min(y1, 1.0f) * h};
    if (!(b.x - a.x >= 1 && b.y - a.y >= 1))
        throw std::invalid_argument("Empty hand tracking region.");
    const Crop roi{(a + b) * 0.5f, std::max(b.x - a.x, b.y - a.y)};
    const Image image{bgra, width, height, rowBytes};
    auto& state = *impl_;
    const Point axis = unit({state.neckAxis.x * w, state.neckAxis.y * h});
    // A curled hand seen through an oblique neck often produces a mirrored
    // result. The index finger usually lies toward the nut, the little
    // finger toward the body. Check both knuckles and fingertips.
    auto plausible = [axis](const HandPose& pose) {
        const auto& p = pose.points;
        return dot((p[17] - p[5]) + (p[20] - p[8]), axis) >= 0;
    };
    const auto right = axis.x < 0 ? axis * -1 : axis;
    std::vector<HandPose> poses;
    auto attempt = [&](const Crop& crop) {
        auto pose = infer(state.landmarks, image, crop);
        if (!plausible(pose)) {
            // Retry aligned to the fretboard rather than the estimated
            // wrist. Keep the original geometry if neither order works.
            const auto alternative = infer(state.landmarks, image, {crop.centre, crop.side, right});
            if (alternative.confidence > 0 && plausible(alternative))
                pose = alternative;
            else
                pose.ambiguous = true;
        }
        if (pose.confidence <= 0) return;
        const auto& points = pose.points;
        const bool inView = std::ranges::any_of(points, [=](Point p) {
            return p.x >= a.x && p.x < b.x && p.y >= a.y && p.y < b.y;
        });
        if (!inView) return;
        for (auto& other : poses) {
            if (length(points[9] - other.points[9]) < crop.side * 0.23f) {
                if (pose.ambiguous != other.ambiguous ? !pose.ambiguous : pose.confidence > other.confidence)
                    other = pose;
                return;
            }
        }
        poses.push_back(pose);
    };

    if (recovery) {
        // A distant player's palm can occupy just a handful of pixels in
        // the full detector input. Overlap the crops at the neck centre.
        const Point shift = (b.x - a.x >= b.y - a.y ? Point{1, 0} : Point{0, 1}) * (roi.side * .19f);
        for (const auto centre : {roi.centre - shift, roi.centre + shift})
            for (const auto& crop : palms(state.detector, image, {centre, roi.side * .62f}))
                attempt(crop);
    } else {
        for (const auto& track : state.tracks)
            attempt(track);
        if (state.frames++ % 6 == 0 || poses.empty() || poses.size() < state.tracks.size()) {
            for (const auto& crop : palms(state.detector, image, roi))
                attempt(crop);
        }
    }
    std::ranges::sort(poses, std::greater<>{}, &HandPose::confidence);
    if (poses.size() > 2) poses.resize(2);
    if (!recovery) state.tracks.clear();
    for (auto& pose : poses) {
        if (!recovery) state.tracks.push_back(follow(pose));
        if (pose.ambiguous) {
            // Relabel whole digits without moving any measured joint.
            // Keep the model's original ordering for crop propagation.
            auto& p = pose.points;
            for (std::size_t j = 0; j < 4; ++j) {
                std::swap(p[5+j], p[17+j]);
                std::swap(p[9+j], p[13+j]);
            }
        }
        for (auto& p : pose.points) {
            p.x /= w;
            p.y /= h;
        }
    }
    return poses;
}
} // namespace choralim::app
