// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <complex>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace choralim::app {

// Worker-thread tracker. Each estimate is independent, even after a seek or
// complete occlusion. Only small luminance patches survive calibration.
class NeckMotion {
public:
    // Reference pixels -> current pixels: (a*x - b*y + tx, b*x + a*y + ty).
    // Confidence measures visual support. Zero always returns identity.
    struct Motion {
        double a = 1, b = 0, tx = 0, ty = 0, confidence = 0;
    };

    // Upright BGRA8 with stride in bytes. Endpoints are normalized, width
    // across the strings is in pixels. The caller retains both frame buffers.
    void setReference(const std::uint8_t* bgra, int width, int height, int stride,
                      double x1, double y1, double x2, double y2, double neckWidth)
    {
        patches_.clear();
        if (!valid(bgra, width, height, stride) || !(neckWidth >= 8 && neckWidth <= std::max(width, height)))
            return;

        const Point start(x1 * width, y1 * height);
        const Point delta((x2 - x1) * width, (y2 - y1) * height);
        const double length = std::abs(delta);
        if (!(length >= 16 && length <= 4.0 * std::max(width, height) && std::isfinite(std::abs(start))))
            return;

        width_ = width;
        height_ = height;
        // Keep the board roughly 16 samples wide at all video resolutions.
        step_ = std::clamp(static_cast<int>(std::round(neckWidth / 16)), 1, 1024);
        const Image image(bgra, width, height, stride, step_);
        const Point normal = delta / length * Point(0, neckWidth);
        // Sample the edges as well as the inlays. Extra rows give the
        // uncovered strings a vote when fingers hide the lower half.
        for (int i = 0; i < columns; ++i) {
            for (double row : { -0.21, 0., 0.21 }) {
                const Point p = (start + delta * (i / (columns - 1.0)) + normal * row - offset()) / double(step_);
                if (!(p.real() >= radius && p.imag() >= radius && p.real() < image.w - radius
                      && p.imag() < image.h - radius))
                    continue;
                const int x = static_cast<int>(std::round(p.real()));
                const int y = static_cast<int>(std::round(p.imag()));
                Patch patch;
                patch.center = Point(x, y);
                patch.column = i;
                for (std::size_t angle = 0; angle < angles.size(); ++angle)
                    patch.patterns[angle] = makePattern(image, patch.center, angles[angle]);
                if (patch.patterns.front().norm == 0 || !hasTexture(patch.patterns.front()))
                    continue;
                patches_.push_back(patch);
            }
        }
    }

    [[nodiscard]] Motion estimate(const std::uint8_t* bgra, int width, int height, int stride) const
    {
        if (patches_.size() < 4 || width != width_ || height != height_ || !valid(bgra, width, height, stride))
            return {};

        const Image image(bgra, width, height, stride, step_);
        Pose best;
        double confidence = 0;
        double bestScore = 0;
        for (std::size_t angle = 0; angle < angles.size(); ++angle) {
            Pose candidate;
            const double score = findPose(image, angle, candidate);
            if (score < 0.9)
                continue;
            const double quality = fit(image, candidate);
            if (score * quality > bestScore) {
                confidence = quality;
                bestScore = score * quality;
                best = candidate;
            }
        }
        if (confidence == 0)
            return {};
        // Convert from the decimated pixel centers to the original frame.
        const Point shift = best.shift * double(step_) + offset() * (1. - best.factor);
        return {best.factor.real(), best.factor.imag(), shift.real(), shift.imag(), confidence};
    }

private:
    using Point = std::complex<double>;
    // Search upright and +/-9 degree templates. The final pose is continuous.
    static constexpr std::array angles{0., 0.16, -0.16};
    static constexpr int columns = 14;
    static constexpr int side = 12, radius = side / 2, area = side * side;
    struct Pattern {
        std::array<std::uint8_t, area> values;
        float mean, norm;
    };
    struct Patch {
        Point center;
        int column;
        std::array<Pattern, angles.size()> patterns;
    };
    struct Match {
        Point position{};
        double score{};
    };
    using Matches = std::array<Match, 4>;
    struct Pose {
        Point factor{1, 0}, shift{};
        Point operator()(Point p) const { return factor * p + shift; }
    };

    static bool plausible(Point factor)
    {
        return factor.real() > 0 && std::abs(factor.imag()) < 0.4
            && std::norm(factor) >= 0.75 * 0.75 && std::norm(factor) <= 1.3 * 1.3;
    }

    static bool valid(const std::uint8_t* pixels, int width, int height, int stride)
    {
        return pixels && width >= side && height >= side && stride / 4 >= width;
    }

    // Box filter before decimation so thin fret wires survive subpixel motion.
    struct Image {
        int w, h;
        std::vector<std::uint8_t> pixels;
        Image(const std::uint8_t* bgra, int width, int height, int stride, int step)
            : w(width / step), h(height / step), pixels(std::size_t(w) * h)
        {
            for (int y = 0; y < h; ++y) {
                for (int x = 0; x < w; ++x) {
                    unsigned sum = 0;
                    for (int j = 0; j < step; ++j) {
                        auto p = bgra + std::size_t(y * step + j) * stride + 4 * x * step;
                        for (int k = 0; k < step; ++k, p += 4)
                            sum += p[0] + 2u * p[1] + p[2];
                    }
                    pixels[std::size_t(y) * w + x] = static_cast<std::uint8_t>(sum / (4u * step * step));
                }
            }
        }

        int searchRange() const { return std::clamp(std::min(w, h) / 4, 16, 48); }

        float sample(Point p) const
        {
            const int x = static_cast<int>(p.real()), y = static_cast<int>(p.imag());
            const float fx = float(p.real() - x), fy = float(p.imag() - y);
            const auto* row = pixels.data() + std::size_t(y) * w + x;
            return (1 - fy) * ((1 - fx) * row[0] + fx * row[1])
                 + fy * ((1 - fx) * row[w] + fx * row[w + 1]);
        }
    };

    static Pattern makePattern(const Image& image, Point center, double angle)
    {
        Pattern pattern;
        const Point dir = std::polar(1., -angle);
        int sum = 0, squares = 0;
        for (int j = 0; j < side; ++j) {
            for (int k = 0; k < side; ++k) {
                const Point p = center + dir * Point(k - radius, j - radius);
                if (p.real() < 0 || p.imag() < 0 || p.real() >= image.w - 1 || p.imag() >= image.h - 1)
                    return {};
                const auto v = static_cast<std::uint8_t>(std::round(image.sample(p)));
                pattern.values[j * side + k] = v;
                sum += v;
                squares += v * v;
            }
        }
        pattern.mean = float(sum) / area;
        const float energy = float(squares) - pattern.mean * float(sum);
        pattern.norm = energy < area * 16 ? 0 : 1 / std::sqrt(energy);
        return pattern;
    }

    // A stripe with no detail in the other direction can slide arbitrarily.
    static bool hasTexture(const Pattern& pattern)
    {
        int xx = 0, yy = 0;
        for (int j = 1; j < side; ++j) {
            for (int k = 1; k < side; ++k) {
                const auto* v = &pattern.values[j * side + k];
                const int dx = v[0] - v[-1], dy = v[0] - v[-side];
                xx += dx * dx;
                yy += dy * dy;
            }
        }
        return std::min(xx, yy) >= area;
    }

    // Zero-mean normalized correlation tolerates exposure changes between frames.
    static double correlation(const Pattern& pattern, float sum, float squares, float dot)
    {
        const float energy = squares - sum * sum / area;
        if (energy < area * 9)
            return 0;
        return (dot - pattern.mean * sum) * pattern.norm / std::sqrt(energy);
    }

    static Matches search(const Image& image, const Patch& patch, std::size_t angle)
    {
        const auto& pattern = patch.patterns[angle];
        if (pattern.norm == 0)
            return {};
        const int range = image.searchRange();
        const int cx = static_cast<int>(patch.center.real()), cy = static_cast<int>(patch.center.imag());
        Matches peaks{};
        for (int y = std::max(radius, cy - range); y <= std::min(image.h - radius, cy + range); ++y) {
            for (int x = std::max(radius, cx - range); x <= std::min(image.w - radius, cx + range); ++x) {
                int sum = 0, squares = 0, dot = 0;
                for (int j = 0; j < side; ++j) {
                    const auto* row = image.pixels.data() + std::size_t(y + j - radius) * image.w + x - radius;
                    for (int k = 0; k < side; ++k) {
                        const int v = row[k];
                        sum += v;
                        squares += v * v;
                        dot += v * pattern.values[j * side + k];
                    }
                }
                const double score = correlation(pattern, float(sum), float(squares), float(dot));
                if (score < 0.55 || score <= peaks.back().score)
                    continue;
                const Point p(x, y);
                auto it = std::find_if(peaks.begin(), peaks.end(), [&](const Match& m) {
                    return std::norm(m.position - p) < 16;
                });
                if (it == peaks.end())
                    --it;
                if (score > it->score) {
                    *it = {p, score};
                    while (it != peaks.begin() && it->score > (it - 1)->score) {
                        std::iter_swap(it, it - 1);
                        --it;
                    }
                }
            }
        }
        return peaks;
    }

    double support(Pose pose, const std::vector<Matches>& matches) const
    {
        double score = 0;
        for (std::size_t k = 0; k < matches.size(); ++k) {
            const Point center = pose(patches_[k].center);
            for (const auto& m : matches[k]) {
                if (!m.score)
                    break;
                const double error = std::norm(center - m.position);
                if (error < 9) {
                    score += (m.score - 0.5) * (1 - error / 9);
                    break;
                }
            }
        }
        return score;
    }

    double findPose(const Image& image, std::size_t angle, Pose& best) const
    {
        double bestScore = 0;
        const Point mid = (patches_.front().center + patches_.back().center) / 2.;
        const double range = image.searchRange();
        std::vector<Matches> matches;
        matches.reserve(patches_.size());
        for (const auto& patch : patches_)
            matches.push_back(search(image, patch, angle));

        // Repeated wires often produce several credible peaks. Test pairs
        // from distant columns, giving each patch at most one vote per pose.
        for (std::size_t i = 0; i < patches_.size(); ++i) {
            const Point origin = patches_[i].center;
            for (std::size_t j = i + 1; j < patches_.size(); ++j) {
                if (patches_[j].column - patches_[i].column < 3)
                    continue;
                const Point baseline = patches_[j].center - origin;
                if (std::norm(baseline) < 64)
                    continue;
                for (const auto& first : matches[i]) {
                    if (!first.score)
                        break;
                    for (const auto& last : matches[j]) {
                        if (!last.score)
                            break;
                        const Point factor = (last.position - first.position) / baseline;
                        if (!plausible(factor) || std::abs(factor.imag() - angles[angle]) > 0.135)
                            continue;
                        const Pose pose{factor, first.position - factor * origin};
                        // Prefer long baselines and use a weak prior against
                        // jumping multiple frets or changing scale abruptly.
                        const double span = (patches_[j].column - patches_[i].column) / (columns - 1.);
                        const double zoom = std::abs(factor) - 1;
                        const double penalty = 1 + 12 * zoom * zoom + std::norm(pose(mid) - mid) / (range * range);
                        const double score = support(pose, matches) * (0.6 + span * 0.6) / penalty;
                        if (score > bestScore) {
                            bestScore = score;
                            best = pose;
                        }
                    }
                }
            }
        }
        return bestScore;
    }

    double fit(const Image& image, Pose& best) const
    {
        // Re-sample using the winning scale and rotation. Fit all agreeing
        // correspondences with weighted least squares in complex coordinates.
        double confidence = 0;
        for (int pass = 0; pass < 3; ++pass) {
            double weight = 0, sumSquares = 0;
            Point from{}, to{}, product{};
            int count = 0, first = patches_.back().column, last = patches_.front().column;
            for (const auto& patch : patches_) {
                const Point predicted = best(patch.center);
                const auto match = refine(image, patch, best, pass == 0 ? 1. : 0.5);
                if (match.score < 0.60)
                    continue;
                const double w = (match.score - 0.55) / (1 + std::norm(predicted - match.position) * 0.9);
                weight += w;
                from += w * patch.center;
                to += w * match.position;
                product += w * std::conj(patch.center) * match.position;
                sumSquares += w * std::norm(patch.center);
                first = std::min(first, patch.column);
                last = std::max(last, patch.column);
                ++count;
            }
            const double spread = weight * sumSquares - std::norm(from);
            if (count < 4 || last - first < 3 || weight < 1 || spread <= 0)
                return 0;
            best.factor = (weight * product - std::conj(from) * to) / spread;
            if (!plausible(best.factor))
                return 0;
            best.shift = (to - best.factor * from) / weight;
            confidence = std::min(1., weight / (0.24 * patches_.size()));
        }
        return confidence;
    }

    static double warpedScore(const Image& image, const Pattern& pattern, Point center, Point factor)
    {
        float sum = 0, squares = 0, dot = 0;
        for (int j = 0; j < side; ++j) {
            Point p = center + factor * Point(-radius, j - radius);
            for (int k = 0; k < side; ++k, p += factor) {
                if (p.real() < 0 || p.imag() < 0 || p.real() >= image.w - 1 || p.imag() >= image.h - 1)
                    return 0;
                const float value = image.sample(p);
                sum += value;
                squares += value * value;
                dot += value * pattern.values[j * side + k];
            }
        }
        return correlation(pattern, sum, squares, dot);
    }

    static Match refine(const Image& image, const Patch& patch, Pose pose, double spacing)
    {
        const auto& pattern = patch.patterns[0];
        Match best{pose(patch.center), 0};
        for (; spacing >= 0.125; spacing *= 0.5) {
            const Point center = best.position;
            const int extent = spacing == 1 ? 2 : 1;
            for (int y = -extent; y <= extent; ++y) {
                for (int x = -extent; x <= extent; ++x) {
                    const Point p = center + Point(x, y) * spacing;
                    const double score = warpedScore(image, pattern, p, pose.factor);
                    if (score > best.score)
                        best = {p, score};
                }
            }
        }
        return best;
    }

    Point offset() const { return Point(1, 1) * ((step_ - 1) * 0.5); }

    int width_{}, height_{}, step_{1};
    std::vector<Patch> patches_;
};

} // namespace choralim::app
