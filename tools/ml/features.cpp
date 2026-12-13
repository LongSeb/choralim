// SPDX-License-Identifier: Apache-2.0
// Convert raw mono little-endian 48 kHz float samples to native VQT magnitudes.
#include <choralim/core/transcription_dsp.hpp>
#include <fstream>
#include <vector>

int main(int argc, char** argv)
{
    if (argc != 3)
        return 1;
    std::ifstream input(argv[1], std::ios::binary | std::ios::ate);
    const auto bytes = static_cast<std::streamoff>(input.tellg());
    if (!input || bytes <= 0 || bytes % sizeof(float) != 0)
        return 2;
    std::vector<float> audio(static_cast<std::size_t>(bytes) / sizeof(float));
    input.seekg(0);
    if (!input.read(reinterpret_cast<char*>(audio.data()), bytes))
        return 3;
    const auto frames = choralim::core::analyzeGuitar(audio);
    std::ofstream output(argv[2], std::ios::binary);
    for (std::size_t i = 0; i < frames.size(); i += 3) {
        const auto& bins = frames[i].raw;
        output.write(reinterpret_cast<const char*>(bins.data()), bins.size() * sizeof(float));
    }
    output.close();
    return output ? 0 : 4;
}
