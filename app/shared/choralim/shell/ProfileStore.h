// SPDX-License-Identifier: GPL-3.0-or-later
//
// ProfileStore — *.choralim-profile.json persistence shared by the standalone app and the DAW
// plugin, so a guitar calibrated in one is immediately available in the other.
//
//   macOS   : ~/Library/Application Support/Choralim/profiles/<id>.choralim-profile.json
//             (JUCE's userApplicationDataDirectory is ~/Library on macOS, so "Application Support"
//             is appended explicitly, matching the app's Choralim.settings location)
//   Windows : %APPDATA%\Choralim\profiles\<id>.choralim-profile.json
//
// Profile ids are file-name slugs. New saves never overwrite another profile: ids are made unique
// (see makeUniqueProfileId); only an explicit re-save of the active profile replaces its file.
//
// Message thread (or host state-restore thread) only: performs file I/O.
#pragma once

#include "choralim/shell/VarHelpers.h"

#include <choralim/core/guitar_profile.hpp>

#include <juce_core/juce_core.h>

#include <algorithm>
#include <cstdint>
#include <optional>
#include <string>

namespace choralim::shell::profiles {

inline constexpr const char* kProfileExtension = ".choralim-profile.json";
inline constexpr int kMaxProfileIdLength = 80;
inline constexpr juce::int64 kMaxProfileFileBytes = 4 * 1024 * 1024;

/// Overridable for tests (and portable installs). Empty = default user application data folder.
inline juce::File& profilesDirectoryOverride()
{
    static juce::File overrideDir;
    return overrideDir;
}

inline juce::File getProfilesDirectory()
{
    if (const auto& dir = profilesDirectoryOverride(); dir != juce::File {})
        return dir;

    auto base = juce::File::getSpecialLocation(juce::File::userApplicationDataDirectory);
#if JUCE_MAC
    base = base.getChildFile("Application Support");
#endif
    return base.getChildFile("Choralim").getChildFile("profiles");
}

/// Lower-case [a-z0-9_-] slug, max 80 chars. Never empty; never contains path separators.
inline juce::String sanitiseProfileId(const juce::String& raw)
{
    const auto trimmed = raw.trim().toLowerCase();
    juce::String slug;
    bool prevDash = false;

    for (int i = 0; i < trimmed.length(); ++i) {
        const auto ch = trimmed[i];
        const bool isAlphaNum = (ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9');
        if (isAlphaNum || ch == '_') {
            slug += ch;
            prevDash = false;
        } else if (!slug.isEmpty() && !prevDash) {
            slug += '-';
            prevDash = true;
        }

        if (slug.length() >= kMaxProfileIdLength)
            break;
    }

    slug = slug.trimCharactersAtEnd("-");
    if (slug.isEmpty())
        slug = "guitar-profile";

    return slug;
}

inline juce::File profileFileForId(const juce::String& profileId)
{
    return getProfilesDirectory().getChildFile(sanitiseProfileId(profileId) + kProfileExtension);
}

inline bool profileExists(const juce::String& profileId)
{
    return profileId.trim().isNotEmpty() && profileFileForId(profileId).existsAsFile();
}

/// Readable base id "<name>-<tuning>-<pickup>". Names with non-ASCII characters (which the slug
/// drops) get a short hash of the full UTF-8 name, so e.g. two differently-named Japanese guitars
/// never collapse onto the same id.
inline juce::String makeProfileIdBase(const juce::String& name,
                                      const juce::String& tuningLabel,
                                      const juce::String& pickupLabel)
{
    const auto trimmedName = name.trim();
    juce::String nameSlug = sanitiseProfileId(trimmedName.isEmpty() ? juce::String { "guitar" } : trimmedName);

    bool hasNonAscii = false;
    for (auto ptr = trimmedName.getCharPointer(); !ptr.isEmpty(); ++ptr) {
        if (*ptr > 127) {
            hasNonAscii = true;
            break;
        }
    }

    if (hasNonAscii) {
        std::uint32_t hash = 2166136261u;
        const auto utf8 = trimmedName.toStdString();
        for (const unsigned char byte : utf8) {
            hash ^= byte;
            hash *= 16777619u;
        }
        nameSlug = nameSlug.substring(0, 48).trimCharactersAtEnd("-") + "-"
                   + juce::String::toHexString(static_cast<int>(hash)).paddedLeft('0', 8);
    }

    const auto tuningSlug = sanitiseProfileId(tuningLabel.isEmpty() ? juce::String { "custom" } : tuningLabel);
    const auto pickupSlug = sanitiseProfileId(pickupLabel.isEmpty() ? juce::String { "bridge" } : pickupLabel);
    return sanitiseProfileId(nameSlug.substring(0, 56) + "-" + tuningSlug.substring(0, 12) + "-"
                             + pickupSlug.substring(0, 10));
}

/// `base` if no profile file uses it, otherwise "<base>-2", "<base>-3", ...
inline juce::String makeUniqueProfileId(const juce::String& base)
{
    const auto clean = sanitiseProfileId(base);
    if (!profileExists(clean))
        return clean;

    for (int suffix = 2; suffix < 1000; ++suffix) {
        const auto tail = "-" + juce::String(suffix);
        const auto candidate = clean.substring(0, kMaxProfileIdLength - tail.length()).trimCharactersAtEnd("-") + tail;
        if (!profileExists(candidate))
            return candidate;
    }

    return sanitiseProfileId(clean.substring(0, 60) + "-" + juce::String(juce::Time::currentTimeMillis()));
}

/// Writes atomically (temp file + rename via juce::File::replaceWithText). Returns an empty
/// string on success, otherwise a human-readable error.
inline juce::String saveProfile(const core::GuitarProfile& profile)
{
    const auto dir = getProfilesDirectory();
    if (const auto result = dir.createDirectory(); result.failed())
        return "Unable to create the profiles folder: " + result.getErrorMessage();

    juce::String id = toJuceString(profile.profileId).trim();
    if (id.isEmpty())
        id = toJuceString(profile.instrument.name).trim();

    const std::string json = core::guitarProfileToJson(profile);
    if (json.empty())
        return "Unable to serialize the guitar profile.";

    const auto file = profileFileForId(id);
    if (!file.replaceWithText(toJuceString(json), false, false, "\n"))
        return "Unable to write " + file.getFileName() + ".";

    return {};
}

inline std::optional<core::GuitarProfile> loadProfileFile(const juce::File& file, juce::String* errorOut = nullptr)
{
    if (!file.existsAsFile()) {
        if (errorOut != nullptr)
            *errorOut = "Profile not found.";
        return std::nullopt;
    }

    if (file.getSize() > kMaxProfileFileBytes) {
        if (errorOut != nullptr)
            *errorOut = "Profile file is too large.";
        return std::nullopt;
    }

    const auto content = file.loadFileAsString();
    if (content.isEmpty()) {
        if (errorOut != nullptr)
            *errorOut = "Profile file is empty.";
        return std::nullopt;
    }

    std::string parseError;
    auto parsed = core::guitarProfileFromJson(content.toStdString(), &parseError);
    if (!parsed.has_value() && errorOut != nullptr)
        *errorOut = "Profile file is invalid: " + toJuceString(parseError);

    return parsed;
}

inline std::optional<core::GuitarProfile> loadProfile(const juce::String& profileId, juce::String* errorOut = nullptr)
{
    if (profileId.trim().isEmpty()) {
        if (errorOut != nullptr)
            *errorOut = "No profile id given.";
        return std::nullopt;
    }

    auto parsed = loadProfileFile(profileFileForId(profileId), errorOut);
    // The file name is the canonical id (what listProfiles reports and saves resolve to).
    if (parsed.has_value())
        parsed->profileId = toStdString(sanitiseProfileId(profileId));
    return parsed;
}

/// Metadata for every readable profile, most recently modified first:
///   [{ profileId, name, stringCount, tuningPresetId, pickupPositionLabel, scaleLengthMm,
///      calibrated, createdUtc, modifiedUtc }]
inline juce::Array<juce::var> listProfiles()
{
    juce::Array<juce::var> result;
    const auto dir = getProfilesDirectory();
    if (!dir.isDirectory())
        return result;

    auto files = dir.findChildFiles(juce::File::findFiles, false, juce::String { "*" } + kProfileExtension);
    std::sort(files.begin(), files.end(), [](const juce::File& a, const juce::File& b) {
        const auto ta = a.getLastModificationTime();
        const auto tb = b.getLastModificationTime();
        if (ta != tb)
            return ta > tb;
        return a.getFileName().compareNatural(b.getFileName()) < 0;
    });

    for (const auto& file : files) {
        const auto parsed = loadProfileFile(file);
        if (!parsed.has_value())
            continue;

        const auto& profile = *parsed;
        // The file name is the canonical id: it is what loadCalibrationProfile resolves.
        const juce::String id = file.getFileName().upToLastOccurrenceOf(kProfileExtension, false, true);

        juce::String name = toJuceString(profile.instrument.name).trim();
        if (name.isEmpty())
            name = id;

        juce::DynamicObject::Ptr meta { new juce::DynamicObject() };
        meta->setProperty("profileId", id);
        meta->setProperty("name", name);
        meta->setProperty("stringCount", static_cast<int>(profile.instrument.stringCount));
        meta->setProperty("tuningPresetId", toJuceString(profile.instrument.tuningPresetId));
        meta->setProperty("pickupPositionLabel", toJuceString(profile.instrument.pickupPositionLabel));
        meta->setProperty("scaleLengthMm", finiteOr(profile.instrument.scaleLengthMm, 635.0));
        meta->setProperty("calibrated", profile.isFullyCalibrated());
        meta->setProperty("createdUtc", toJuceString(profile.createdUtc));
        meta->setProperty("modifiedUtc", file.getLastModificationTime().toISO8601(false));
        result.add(juce::var { meta.get() });
    }

    return result;
}

} // namespace choralim::shell::profiles
