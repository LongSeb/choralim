# SPDX-License-Identifier: Apache-2.0
"""Assemble portable preview archives when signed installers aren't configured."""
import shutil
import subprocess
import sys
from pathlib import Path
from tempfile import TemporaryDirectory
from zipfile import ZipFile

ROOT = Path(__file__).resolve().parents[1]


def package(build, output, version):
    if sys.platform not in ("darwin", "win32"):
        raise ValueError("Package on a native Windows or macOS runner.")
    mac = sys.platform == "darwin"
    platform = "macOS-universal" if mac else "Windows-x64"
    dest = output / f"Choralim-{version}-{platform}-unsigned.zip"
    output.mkdir(parents=True, exist_ok=True)
    app = build / "app/Choralim_artefacts/Release"
    plugins = build / "plugin/ChoralimPlugin_artefacts/Release"
    with TemporaryDirectory() as work:
        stage = Path(work) / "Choralim"
        notices = stage / "Licenses"
        notices.mkdir(parents=True)
        for license_file in ("LICENSE", "LICENSE-GPL-3.0", "core/libchoralim-core/src/engraving/OFL.txt"):
            shutil.copy2(ROOT / license_file, notices)
        shutil.copytree(plugins / "VST3/Choralim.vst3", stage / "Choralim.vst3", symlinks=True)
        if mac:
            for exe in ("Choralim", "choralim-scanner", "choralim-plugin-host"):
                subprocess.run(["lipo", app / "Choralim.app/Contents/MacOS" / exe,
                                "-verify_arch", "arm64", "x86_64"], check=True)
            for src in (app / "Choralim.app", plugins / "AU/Choralim.component"):
                shutil.copytree(src, stage / src.name, symlinks=True)
            subprocess.run(["ditto", "-c", "-k", "--keepParent", stage, dest], check=True)
        else:
            for name in ("Choralim.exe", "choralim-scanner.exe", "choralim-plugin-host.exe",
                         "standard.onnx", "onnxruntime.dll", "DirectML.dll"):
                shutil.copy2(app / name, stage)
            shared = app / "onnxruntime_providers_shared.dll"
            if shared.exists():
                shutil.copy2(shared, stage)
            for name in ("LICENSE", "Privacy.md", "ThirdPartyNotices.txt"):
                shutil.copy2(build / "_deps/choralim_ort-src" / name, notices / ("ORT-" + name))
            shutil.copy2(ROOT / "models/README.md", stage / "MODEL.md")
            shutil.make_archive(str(dest.with_suffix("")), "zip", work, stage.name)
    with ZipFile(dest) as archive:
        if archive.testzip() is not None:
            raise ValueError(f"Invalid archive: {dest}")
    print(dest)


if __name__ == "__main__":
    package(Path(sys.argv[1]), Path(sys.argv[2]), sys.argv[3])
