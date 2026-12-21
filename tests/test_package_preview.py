# SPDX-License-Identifier: Apache-2.0
"""Check optional DAW bundles without writing to an installed plug-in folder."""
import sys
import unittest
from pathlib import Path
from tempfile import TemporaryDirectory
from unittest.mock import patch
from zipfile import ZipFile

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "scripts"))
import package_preview as preview


class PreviewTests(unittest.TestCase):
    def setUp(self):
        temp = TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.stage = Path(temp.name) / "Choralim"
        self.stage.mkdir()
        self.plugins = Path(temp.name) / "build"
        self.vst = self.plugins / "VST3/Choralim.vst3/Contents"
        self.optional = self.stage / "Optional Plug-ins"

    def windows_fixture(self):
        binary = self.vst / "x86_64-win/Choralim.vst3"
        binary.parent.mkdir(parents=True)
        binary.write_bytes(b"VST3")
        for name in ("standard.onnx", "onnxruntime.dll", "DirectML.dll"):
            (self.stage / name).write_bytes(name.encode())
        return binary

    def test_windows_standalone_folder_not_needed_after_install(self):
        binary = self.windows_fixture()
        shared = "onnxruntime_providers_shared.dll"
        (self.stage / shared).write_bytes(b"providers")
        preview.stage_plugins(self.plugins, self.stage, mac=False, runtime=None)
        installed = self.optional / "Choralim.vst3/Contents/x86_64-win"
        self.assertEqual((installed / binary.name).read_bytes(), b"VST3")
        for name in ("standard.onnx", "onnxruntime.dll", "DirectML.dll", shared):
            self.assertEqual((installed / name).read_bytes(), (self.stage / name).read_bytes())
        companions = self.optional / "Track companions"
        for name in ("fl/device_Choralim.py", "live/ChoralimTrackGate.maxpat", "live/choralim-track-gate.js"):
            self.assertTrue((companions / name).is_file())
        self.assertFalse(list(companions.rglob("*test*")))
        self.assertFalse((binary.parent / "standard.onnx").exists())
        self.assertIn("%LOCALAPPDATA%", (self.optional / "INSTALL.txt").read_text(encoding="utf-8"))
        self.assertFalse((self.optional / "Choralim.component").exists())
        self.assertFalse(list(self.optional.glob("*.command")))

    def test_windows_archive_without_optional_provider(self):
        build = self.stage.parent / "fixture"
        self.plugins = build / "plugin/ChoralimPlugin_artefacts/Release"
        self.vst = self.plugins / "VST3/Choralim.vst3/Contents"
        self.windows_fixture()
        app = build / "app/Choralim_artefacts/Release"
        app.mkdir(parents=True)
        for name in ("Choralim.exe", "choralim-scanner.exe", "choralim-plugin-host.exe",
                     "DirectML.dll", "onnxruntime.dll"):
            (app / name).write_bytes(name.encode())
        model = (preview.ROOT / "models/standard.onnx").read_bytes()
        (app / "standard.onnx").write_bytes(model)
        for name in ("guitar.onnx", "DEMUCS-LICENSE.txt"):
            (app / name).write_bytes(b"studio only")
        for sdk, names in (("ort", ["LICENSE", "Privacy.md", "ThirdPartyNotices.txt"]),
                           ("directml", ["LICENSE.txt", "LICENSE-CODE.txt", "ThirdPartyNotices.txt"])):
            folder = build / f"_deps/choralim_{sdk}-src"
            folder.mkdir(parents=True)
            for name in names:
                (folder / name).touch()
        with patch.object(preview, "sys", platform="win32"), patch.object(preview, "add_notices"):
            preview.package(build, self.stage, "test")
        with ZipFile(self.stage / "Choralim-test-Windows-x64-unsigned.zip") as archive:
            plugin = "Choralim/Optional Plug-ins/Choralim.vst3/Contents/x86_64-win/"
            self.assertEqual(archive.read(plugin + "standard.onnx"), model)
            for name in ("guitar.onnx", "DEMUCS-LICENSE.txt"):
                self.assertNotIn(plugin + name, archive.namelist())
                self.assertEqual(archive.read("Choralim/" + name), b"studio only")
            self.assertEqual(archive.read(plugin + "onnxruntime.dll"), b"onnxruntime.dll")
            self.assertNotIn(plugin + "onnxruntime_providers_shared.dll", archive.namelist())
            self.assertIn("Choralim/Optional Plug-ins/INSTALL.txt", archive.namelist())

    def test_windows_requires_x64_module(self):
        self.windows_fixture().unlink()
        with self.assertRaisesRegex(ValueError, "x64 VST3"):
            preview.stage_plugins(self.plugins, self.stage, mac=False, runtime=None)

    def test_windows_requires_runtime(self):
        self.windows_fixture()
        (self.stage / "onnxruntime.dll").unlink()
        with self.assertRaises(FileNotFoundError):
            preview.stage_plugins(self.plugins, self.stage, mac=False, runtime=None)

    def test_model_cannot_silently_differ(self):
        model = self.stage / "standard.onnx"
        model.write_bytes(b"stale model")
        with self.assertRaisesRegex(ValueError, "differs"):
            preview.verify_model(model)

    def mac_fixture(self):
        self.vst.mkdir(parents=True)
        (self.plugins / "AU/Choralim.component/Contents").mkdir(parents=True)

    def test_universal_has_both_formats_and_requires_both_architectures(self):
        self.mac_fixture()
        with patch.object(preview.subprocess, "run") as run, \
                patch.object(preview.subprocess, "check_output", return_value=""):
            preview.stage_plugins(self.plugins, self.stage, mac=True, runtime=None)
        self.assertTrue((self.optional / "Install Choralim Plug-ins.command").is_file())
        for name in ("Choralim.component", "Choralim.vst3"):
            bundle = self.optional / name
            run.assert_any_call(["lipo", bundle / "Contents/MacOS/Choralim", "-verify_arch",
                                 "arm64", "x86_64"], check=True)
            run.assert_any_call(["codesign", "--verify", "--deep", "--strict", bundle], check=True)
        self.assertFalse(list(self.optional.rglob("*.onnx")))

    def test_arm64_runtime_is_local_to_each_bundle_and_signed_inside_out(self):
        self.mac_fixture()
        runtime = self.plugins / "sdk"
        (runtime / "lib").mkdir(parents=True)
        (runtime / "lib/libonnxruntime.dylib").write_bytes(b"arm64")
        version = "libonnxruntime.1.24.4.dylib"
        sdk = "@rpath/" + version
        local = "@loader_path/../Frameworks/" + version
        rpath = "cmd LC_RPATH\ncmdsize 40\npath /build/sdk/lib (offset 12)"
        with patch.object(preview.subprocess, "run") as run, \
                patch.object(preview.subprocess, "check_output", side_effect=[sdk, sdk, rpath, local] * 2):
            preview.stage_plugins(self.plugins, self.stage, mac=True, runtime=runtime)
        signed = [c.args[0][-1] for c in run.call_args_list if c.args[0][:2] == ["codesign", "--force"]]
        for name in ("Choralim.component", "Choralim.vst3"):
            bundle = self.optional / name
            exe = bundle / "Contents/MacOS/Choralim"
            library = bundle / "Contents/Frameworks" / version
            self.assertEqual(library.read_bytes(), b"arm64")
            preview.verify_model(bundle / "Contents/Resources/standard.onnx")
            run.assert_any_call(["install_name_tool", "-delete_rpath", "/build/sdk/lib", exe], check=True)
            run.assert_any_call(["install_name_tool", "-change", sdk, local, exe], check=True)
            self.assertLess(signed.index(library), signed.index(bundle))
            run.assert_any_call(["codesign", "--verify", "--deep", "--strict", bundle], check=True)


if __name__ == "__main__":
    unittest.main()
