# SPDX-License-Identifier: Apache-2.0
"""Assemble portable preview archives when signed installers aren't configured."""
import shutil
import subprocess
import sys
from pathlib import Path
from tempfile import TemporaryDirectory
from zipfile import ZipFile

ROOT = Path(__file__).resolve().parents[1]


def add_notices(build, notices):
    for license_file in ("LICENSE", "LICENSE-GPL-3.0", "LICENSE-AGPL-3.0",
                         "core/libchoralim-core/src/engraving/OFL.txt"):
        shutil.copy2(ROOT / license_file, notices)
    juce = build / "_deps/juce-src"
    shutil.copy2(juce / "LICENSE.md", notices / "JUCE-LICENSE.md")
    for name, path in {
        "VST3": "juce_audio_processors_headless/format_types/VST3_SDK/LICENSE.txt",
        "AudioUnitSDK": "juce_audio_plugin_client/AU/AudioUnitSDK/LICENSE.txt",
        "zlib": "juce_core/zip/zlib/LICENSE",
        "libpng": "juce_graphics/image_formats/pnglib/LICENSE",
        "SheenBidi": "juce_graphics/unicode/sheenbidi/LICENSE",
    }.items():
        shutil.copy2(juce / "modules" / path, notices / f"{name}-LICENSE.txt")
    if sys.platform == "win32":
        sdk, = (build / "_deps/webview2").glob("Microsoft.Web.WebView2.*/build/native/include/WebView2.h")
        for name in ("LICENSE.txt", "NOTICE.txt"):
            shutil.copy2(sdk.parents[3] / name, notices / ("WebView2-" + name))


def sign_mac_bundle(bundle, runtime=None):
    """Sign from the bundled runtime outwards, with no dependency on the DAW's paths."""
    app = bundle.suffix == ".app"
    contents = bundle / "Contents"
    helpers = ["choralim-scanner", "choralim-plugin-host"] if app else []
    executables = [contents / "MacOS" / name for name in [*helpers, "Choralim"]]
    if app and not list((contents / "Resources").glob("*.icns")):
        raise ValueError("Missing macOS app icon")
    if runtime:
        frameworks = contents / "Frameworks"
        frameworks.mkdir(exist_ok=True)
        library = (runtime / "lib/libonnxruntime.dylib").resolve(strict=True)
        # The SDK can ship a regular, unversioned file with a versioned install name.
        install_name = subprocess.check_output(["otool", "-D", library], text=True).splitlines()[-1].strip()
        if not install_name.startswith("@rpath/libonnxruntime.") or not install_name.endswith(".dylib"):
            raise ValueError(f"Unexpected ONNX Runtime install name: {install_name}")
        copy = frameworks / Path(install_name).name
        shutil.copy2(library, copy)
        copy.chmod(0o755)
        subprocess.run(["lipo", copy, "-verify_arch", "arm64"], check=True)
        subprocess.run(["codesign", "--force", "--sign", "-", copy], check=True)
        model = contents / "Resources/standard.onnx"
        if not app:
            model.parent.mkdir(exist_ok=True)
            shutil.copy2(ROOT / "models/standard.onnx", model)
        verify_model(model)
        if app:
            for name in ("guitar.onnx", "DEMUCS-LICENSE.txt"):
                if (model.parent / name).read_bytes() != (ROOT / "models" / name).read_bytes():
                    raise ValueError(f"Incorrect standalone resource {name}")
    for exe in executables:
        subprocess.run(["lipo", exe, "-verify_arch", "arm64", *([] if runtime else ["x86_64"])], check=True)
        links = subprocess.check_output(["otool", "-L", exe], text=True)
        if not runtime and "libonnxruntime" in links:
            raise ValueError(f"Unexpected ONNX dependency in universal build: {exe}")
        if runtime:
            # CMake embeds the build SDK's absolute search path. A plug-in's
            # @executable_path is the DAW, so bind directly to the local copy.
            commands = subprocess.check_output(["otool", "-l", exe], text=True).splitlines()
            paths = [commands[i + 2].strip().removeprefix("path ").rsplit(" (offset ", 1)[0]
                     for i, line in enumerate(commands) if line.strip() == "cmd LC_RPATH"]
            for path in set(paths):
                if path.startswith("/"):
                    subprocess.run(["install_name_tool", "-delete_rpath", path, exe], check=True)
            if exe.name == "Choralim" or "libonnxruntime" in links:
                if install_name not in links:
                    raise ValueError(f"{exe} does not link the staged {install_name}")
                local = f"@loader_path/../Frameworks/{copy.name}"
                subprocess.run(["install_name_tool", "-change", install_name, local, exe], check=True)
                if local not in subprocess.check_output(["otool", "-L", exe], text=True):
                    raise ValueError(f"{exe} does not resolve its bundled runtime")
        subprocess.run(["codesign", "--force", "--sign", "-", exe], check=True)
    subprocess.run(["codesign", "--force", "--sign", "-", bundle], check=True)
    subprocess.run(["codesign", "--verify", "--deep", "--strict", bundle], check=True)
    for helper in executables[:-1]:
        subprocess.run([helper, "--protocol"], check=True, timeout=20)


def verify_model(model):
    if model.read_bytes() != (ROOT / "models/standard.onnx").read_bytes():
        raise ValueError(f"Packaged model differs from the release source: {model}")


def copy_windows_runtime(source, destination):
    for name in ("standard.onnx", "onnxruntime.dll", "DirectML.dll"):
        shutil.copy2(source / name, destination)
    shared = source / "onnxruntime_providers_shared.dll"
    if shared.exists():
        shutil.copy2(shared, destination)


def stage_plugins(plugins, stage, *, mac, runtime):
    # Extraction and standalone launch never write to a DAW's scan directories.
    optional = stage / "Optional Plug-ins"
    optional.mkdir()
    shutil.copytree(ROOT / "plugin/bridges", optional / "Track companions",
                    ignore=shutil.ignore_patterns("__pycache__", "test_*", "*.test.cjs", "*.pyc", ".DS_Store"))
    shutil.copy2(ROOT / "docs/qa/DAW_INSERT.md", optional / "INSTALL.txt")
    vst = optional / "Choralim.vst3"
    shutil.copytree(plugins / "VST3/Choralim.vst3", vst)
    if mac:
        installer = optional / "Install Choralim Plug-ins.command"
        shutil.copy2(ROOT / "scripts/install_plugins.command", installer)
        installer.chmod(0o755)
        au = optional / "Choralim.component"
        shutil.copytree(plugins / "AU/Choralim.component", au)
        for bundle in (vst, au):
            sign_mac_bundle(bundle, runtime)
    else:
        # A VST3 installed alone cannot rely on files next to Choralim.exe.
        binary_dir = vst / "Contents/x86_64-win"
        if not (binary_dir / "Choralim.vst3").is_file():
            raise ValueError("Missing Windows x64 VST3 module")
        copy_windows_runtime(stage, binary_dir)


def package(build, output, version, *, apple_silicon=False):
    if sys.platform not in ("darwin", "win32"):
        raise ValueError("Package on a native Windows or macOS runner.")
    mac = sys.platform == "darwin"
    if apple_silicon and not mac:
        raise ValueError("Package Apple silicon on macOS.")
    platform = "macOS-arm64" if apple_silicon else "macOS-universal" if mac else "Windows-x64"
    signature = "adhoc" if mac else "unsigned"
    dest = output / f"Choralim-{version}-{platform}-{signature}.zip"
    output.mkdir(parents=True, exist_ok=True)
    app = build / "app/Choralim_artefacts/Release"
    plugins = build / "plugin/ChoralimPlugin_artefacts/Release"
    with TemporaryDirectory() as work:
        stage = Path(work) / "Choralim"
        notices = stage / "Licenses"
        notices.mkdir(parents=True)
        add_notices(build, notices)
        runtime = build / "_deps/choralim_ort-src" if apple_silicon else None
        if mac:
            shutil.copytree(app / "Choralim.app", stage / "Choralim.app", symlinks=True)
            if runtime:
                for name in ("LICENSE", "Privacy.md", "ThirdPartyNotices.txt"):
                    shutil.copy2(runtime / name, notices / ("ORT-" + name))
                shutil.copy2(ROOT / "models/README.md", stage / "MODEL.md")
            sign_mac_bundle(stage / "Choralim.app", runtime)
        else:
            for name in ("Choralim.exe", "choralim-scanner.exe", "choralim-plugin-host.exe"):
                shutil.copy2(app / name, stage)
            copy_windows_runtime(app, stage)
            verify_model(stage / "standard.onnx")
            for name in ("guitar.onnx", "DEMUCS-LICENSE.txt"):
                shutil.copy2(app / name, stage / name)
            for name in ("LICENSE", "Privacy.md", "ThirdPartyNotices.txt"):
                shutil.copy2(build / "_deps/choralim_ort-src" / name, notices / ("ORT-" + name))
            for name in ("LICENSE.txt", "LICENSE-CODE.txt", "ThirdPartyNotices.txt"):
                shutil.copy2(build / "_deps/choralim_directml-src" / name, notices / ("DirectML-" + name))
            shutil.copy2(ROOT / "models/README.md", stage / "MODEL.md")
        stage_plugins(plugins, stage, mac=mac, runtime=runtime)
        if mac:
            subprocess.run(["ditto", "-c", "-k", "--keepParent", stage, dest], check=True)
        else:
            shutil.make_archive(str(dest.with_suffix("")), "zip", work, stage.name)
    with ZipFile(dest) as archive:
        if archive.testzip() is not None:
            raise ValueError(f"Invalid archive: {dest}")
    print(dest)


if __name__ == "__main__":
    import argparse
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("build", type=Path)
    parser.add_argument("output", type=Path)
    parser.add_argument("version")
    parser.add_argument("--apple-silicon", action="store_true", help="arm64 app and plug-ins with CoreML")
    package(**vars(parser.parse_args()))
