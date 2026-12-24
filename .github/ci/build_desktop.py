# SPDX-License-Identifier: Apache-2.0
"""Build a desktop CI or release target without shell-specific quoting."""
import os
import subprocess
import sys
from pathlib import Path

variant = os.environ["VARIANT"]
args = ["-DCMAKE_BUILD_TYPE=Release", f"-DPython3_EXECUTABLE={sys.executable}", "-DCHORALIM_BUILD_TESTS=ON",
        "-DCHORALIM_BUILD_APP=ON", "-DCHORALIM_BUILD_PLUGIN=ON", "-DCHORALIM_BUILD_HOST=ON"]
if variant == "windows" and sys.platform == "win32":
    args += ["-DCHORALIM_ENABLE_ONNX=ON", "-DCHORALIM_ENABLE_WEBVIEW2=ON"]
elif variant in ("apple-silicon", "macos") and sys.platform == "darwin":
    args += ["-DCHORALIM_ENABLE_OPENAI_REVIEW=OFF"]
    if variant == "apple-silicon":
        args += ["-DCHORALIM_ENABLE_ONNX=ON", "-DCMAKE_OSX_ARCHITECTURES=arm64",
                 "-DCMAKE_OSX_DEPLOYMENT_TARGET=14.0"]
    else:
        args += ["-DCHORALIM_ENABLE_ONNX=OFF", "-DCMAKE_OSX_ARCHITECTURES=arm64;x86_64",
                 "-DCMAKE_OSX_DEPLOYMENT_TARGET=13.0"]
else:
    sys.exit(f"Unexpected desktop variant {variant} on {sys.platform}")

# Without an explicit source override FetchContent may clone again on a clean runner.
if os.environ["SOURCE_CACHE_HIT"] == "true":
    for name in ("juce", "catch2", "choralim_ort", "choralim_directml"):
        source = Path("build/_deps", name + "-src")
        if source.is_dir():
            args.append(f"-DFETCHCONTENT_SOURCE_DIR_{name.upper()}={source.resolve()}")
if os.environ["COMPILER_CACHE"] == "true":
    args += ["-DCMAKE_C_COMPILER_LAUNCHER=sccache", "-DCMAKE_CXX_COMPILER_LAUNCHER=sccache"]

subprocess.run(["cmake", "-S", ".", "-B", "build", "-G", "Ninja", *args], check=True)
if variant == "windows" and not list(Path("build/_deps/webview2").glob(
        "Microsoft.Web.WebView2.*/build/native/include/WebView2.h")):
    sys.exit("WebView2 SDK missing. Refusing to ship a Windows build without the browser backend.")
subprocess.run(["cmake", "--build", "build", "--parallel"], check=True)
subprocess.run([sys.executable, "scripts/check_desktop.py", "build"], check=True)

# The macOS packager already probes the helpers when checking signatures.
if variant == "windows":
    app = Path("build/app/Choralim_artefacts/Release").resolve()
    for helper in ("choralim-plugin-host.exe", "choralim-scanner.exe"):
        subprocess.run([app / helper, "--protocol"], cwd=app, timeout=20, check=True)
