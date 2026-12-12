"""Exercise the actual stop handler with controlled GPU and artifact outcomes."""

import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

from skylighting_settings_test import block


ROOT = Path(__file__).resolve().parents[1]


class RenderMapGpuTimingBridgeTests(unittest.TestCase):
    def test_stop_retry_and_capture_owned_timings(self):
        bridge = (ROOT / "src/RenderMap/DevBenchBridge.cpp").read_text(encoding="utf-8")
        profiler = (ROOT / "src/Profiler.h").read_text(encoding="utf-8")
        driver = (ROOT / "tests/render_map_gpu_timing_bridge_test.cpp").read_text(encoding="utf-8")
        snapshots = "\n".join(block(profiler, signature) + ";" for signature in (
            "struct RenderMapTimerSnapshot", "enum class RenderMapEventTimingStatus",
            "struct RenderMapEventTimingSnapshot", "struct RenderMapTimingSnapshot",
        ))
        for marker, replacement in (
            ("PROFILER_SNAPSHOT_TYPES", snapshots),
            ("CAPTURE_ARTIFACT_STATE", block(bridge, "struct CaptureArtifactState") + ";"),
            ("PRUNE_ARTIFACT_STATE", block(bridge.replace("a_protectedCaptureId = {}", "a_protectedCaptureId"), "void PruneArtifactState(")),
            ("CONTROL_FAILURE", block(bridge, "json ControlFailure(")),
            ("STOP_HANDLER", block(bridge, 'if (action == "stop")')),
        ):
            driver = driver.replace(marker, replacement)
        compiler = os.environ.get("CXX") or shutil.which("cl") or shutil.which("g++") or shutil.which("clang++")
        self.assertIsNotNone(compiler, "A C++23 compiler is required")
        sources = [ROOT / source for source in (
            "src/Api/ServiceFoundation.cpp", "src/RenderMap/Controller.cpp",
            "src/RenderMap/Runtime.cpp", "src/RenderMap/Collector.cpp",
        )]
        with tempfile.TemporaryDirectory(prefix="csx-render-map-stop-") as temporary:
            directory = Path(temporary)
            cpp = directory / "stop.cpp"
            executable = directory / ("stop.exe" if os.name == "nt" else "stop")
            cpp.write_text(driver, encoding="utf-8")
            includes = [ROOT / "src", Path(os.environ["CSX_JSON_INCLUDE"])]
            if Path(compiler).name.lower() in ("cl", "cl.exe"):
                command = [compiler, "/nologo", "/std:c++latest", "/EHsc", "/O2", "/W4",
                           "/DNOMINMAX", "/DWIN32_LEAN_AND_MEAN", "/DCSX_RENDER_MAP_CONTROLLER_TESTING",
                           *(f"/I{path}" for path in includes), str(cpp),
                           *(str(source) for source in sources), f"/Fe:{executable}"]
            else:
                command = [compiler, "-std=c++23", "-O2", "-Wall", "-Wextra", "-pthread", "-DCSX_RENDER_MAP_CONTROLLER_TESTING",
                           *(f"-I{path}" for path in includes), str(cpp),
                           *(str(source) for source in sources), "-o", str(executable)]
            compiled = subprocess.run(command, cwd=directory, capture_output=True, text=True, timeout=120)
            self.assertEqual(compiled.returncode, 0, compiled.stdout + compiled.stderr)
            result = subprocess.run([str(executable)], capture_output=True, text=True, timeout=15)
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)


if __name__ == "__main__":
    unittest.main()
