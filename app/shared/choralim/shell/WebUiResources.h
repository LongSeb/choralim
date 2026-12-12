// SPDX-License-Identifier: GPL-3.0-or-later
//
// Serves the ChoralimWebUI binary-data bundle to a JUCE 8 WebBrowserComponent resource provider.
// Shared by the standalone app and the DAW plugin editor.
#pragma once

#include <ChoralimWebUI.h>

#include <juce_gui_extra/juce_gui_extra.h>

#include <cstddef>
#include <optional>

namespace choralim::shell {

#if JUCE_WEB_BROWSER_RESOURCE_PROVIDER_AVAILABLE

inline const char* mimeTypeForFile(const juce::String& fileName)
{
    const auto extension = fileName.fromLastOccurrenceOf(".", false, false).toLowerCase();

    if (extension == "html" || extension == "htm") return "text/html";
    if (extension == "css")                        return "text/css";
    if (extension == "js" || extension == "mjs")   return "application/javascript";
    if (extension == "json")                       return "application/json";
    if (extension == "svg")                        return "image/svg+xml";
    if (extension == "png")                        return "image/png";
    if (extension == "jpg" || extension == "jpeg") return "image/jpeg";
    if (extension == "woff2")                      return "font/woff2";
    if (extension == "woff")                       return "font/woff";
    return "application/octet-stream";
}

/// Requests arrive as paths ("/", "/index.html", "/styles/tokens.css", "/src/bridge.js"), possibly
/// with a scheme/host prefix or a query string. juce_add_binary_data records only basenames in
/// originalFilenames, so the request's basename is matched against that table.
inline std::optional<juce::WebBrowserComponent::Resource> serveWebUiResource(const juce::String& url)
{
    auto path = url.upToFirstOccurrenceOf("?", false, false).upToFirstOccurrenceOf("#", false, false);

    if (path.contains("://"))
        path = path.fromFirstOccurrenceOf("://", false, false).fromFirstOccurrenceOf("/", true, false);

    if (path.isEmpty() || path.endsWithChar('/'))
        path += "index.html";

    const auto fileName = path.fromLastOccurrenceOf("/", false, false);
    if (fileName.isEmpty())
        return std::nullopt;

    for (int index = 0; index < ChoralimWebUI::namedResourceListSize; ++index) {
        if (fileName != juce::String { ChoralimWebUI::originalFilenames[index] })
            continue;

        int size = 0;
        const char* data = ChoralimWebUI::getNamedResource(ChoralimWebUI::namedResourceList[index], size);
        if (data == nullptr || size <= 0)
            return std::nullopt;

        const auto* bytes = reinterpret_cast<const std::byte*>(data);

        juce::WebBrowserComponent::Resource resource;
        resource.data.assign(bytes, bytes + size);
        resource.mimeType = mimeTypeForFile(fileName);
        return resource;
    }

    return std::nullopt;
}

#endif // JUCE_WEB_BROWSER_RESOURCE_PROVIDER_AVAILABLE

} // namespace choralim::shell
