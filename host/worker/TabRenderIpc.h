// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <choralim/host/MonitorSharedMemory.h>

#include <charconv>
#include <stdexcept>

namespace choralim::host::tab {

// One request per process. No native pointers, plugin logs or paths on the
// command line. The studio retains its own dimensions when reading the reply.
struct Event {
    std::uint32_t frame;
    std::uint8_t data[3];
    std::uint8_t reserved = 0;
};

enum class Result : std::uint32_t {
    waiting, ready, invalid, instrument, effect, layout, latency, processing, complete
};

constexpr std::uint32_t protocolMagic = 0x54414201;

struct Header {
    std::atomic<Result> result { Result::waiting };
    std::uint32_t magic = protocolMagic;
    std::uint32_t frames = 0;
    std::uint32_t eventCount = 0;
    double rate = 0;
    char instrument[4096] {};
    char effect[4096] {};
};

static_assert(std::atomic<Result>::is_always_lock_free);
static_assert(sizeof(Event) == 8 && sizeof(Header) % alignof(Event) == 0);

constexpr std::size_t maxFrames = 128'000'000;
constexpr std::size_t maxEvents = 2'000'000;

inline std::size_t mappingSize(std::size_t frames, std::size_t events)
{
    if (frames == 0 || frames > maxFrames || events > maxEvents)
        throw std::runtime_error("The tab is too large to render with VST3.");
    return sizeof(Header) + events * sizeof(Event) + 2 * frames * sizeof(float);
}

// Both views live only for the duration of a single render. Windows frees the
// pagefile mapping when the last handle closes. POSIX removes the name as soon
// as the worker attaches, or on studio cleanup if launch failed.
class Mapping {
public:
    Mapping() = default;
    Mapping(const Mapping&) = delete;
    Mapping& operator=(const Mapping&) = delete;

    ~Mapping()
    {
#if defined(_WIN32)
        if (header) ::UnmapViewOfFile(header);
        if (handle) ::CloseHandle(handle);
#else
        if (header) ::munmap(header, bytes);
        if (owner) ::shm_unlink(name.c_str());
#endif
    }

    void attach(const std::string& token, bool create)
    {
        const auto separator = token.find('_');
        if (separator != 24 || token.find_first_not_of("0123456789abcdef_") != token.npos)
            throw std::runtime_error("Invalid tab render session.");
        const auto end = token.data() + token.size();
        const auto parsed = std::from_chars(token.data() + separator + 1, end, bytes);
        if (parsed.ec != std::errc{} || parsed.ptr != end ||
            bytes < sizeof(Header) || bytes > mappingSize(maxFrames, maxEvents))
            throw std::runtime_error("Invalid tab render size.");

        const auto id = token.substr(0, separator);
        constexpr auto failure = "Could not allocate shared memory for tab playback.";
#if defined(_WIN32)
        const auto name = L"Local\\ChoralimTab_" + std::wstring(id.begin(), id.end());
        if (create) {
            handle = ::CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0,
                                          static_cast<DWORD>(bytes), name.c_str());
            if (handle && ::GetLastError() == ERROR_ALREADY_EXISTS)
                throw std::runtime_error(failure);
        } else {
            handle = ::OpenFileMappingW(FILE_MAP_ALL_ACCESS, FALSE, name.c_str());
        }
        if (!handle) throw std::runtime_error(failure);
        void* view = ::MapViewOfFile(handle, FILE_MAP_ALL_ACCESS, 0, 0, bytes);
        if (!view) throw std::runtime_error(failure);
#else
        name = "/ctab_" + id;
        const int fd = ::shm_open(name.c_str(), O_RDWR | (create ? O_CREAT | O_EXCL : 0), 0600);
        if (fd < 0) throw std::runtime_error(failure);
        owner = create;
        struct stat info {};
        const auto size = static_cast<off_t>(bytes);
        const bool valid = create ? ::ftruncate(fd, size) == 0
                                  : ::fstat(fd, &info) == 0 && info.st_size >= size;
        void* view = valid ? ::mmap(nullptr, bytes, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0) : MAP_FAILED;
        ::close(fd);
        if (view == MAP_FAILED) throw std::runtime_error(failure);
        if (!create) ::shm_unlink(name.c_str());
#endif
        header = create ? new (view) Header() : static_cast<Header*>(view);
    }

    Event* events() const { return reinterpret_cast<Event*>(header + 1); }
    float* left(std::size_t count) const { return reinterpret_cast<float*>(events() + count); }

    Header* header = nullptr;
    std::size_t bytes = 0;

private:
#if defined(_WIN32)
    HANDLE handle = nullptr;
#else
    std::string name;
    bool owner = false;
#endif
};

int run(const std::string& token);

} // namespace choralim::host::tab
