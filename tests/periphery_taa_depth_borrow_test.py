"""Check production FSR/DLSS TAA depth selection and both raw-copy request routes."""

import os
from pathlib import Path
import re
import shutil
import subprocess
import tempfile
import unittest

from skylighting_settings_test import block


ROOT = Path(__file__).resolve().parents[1]


def assignment(source, declaration):
    start = source.index(declaration)
    return source[start:source.index(";", start) + 1]


class PeripheryTAADepthBorrowTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.composite = (ROOT / "src/Features/Upscaling/FoveatedVendorDispatch.cpp").read_text(encoding="utf-8")
        cls.resources = (ROOT / "src/Features/Upscaling/VRVendorResources.cpp").read_text(encoding="utf-8")
        cls.inputs = (ROOT / "src/Features/Upscaling/VRSubmitInputs.cpp").read_text(encoding="utf-8")
        cls.submit = (ROOT / "src/Features/Upscaling/VRSubmit.cpp").read_text(encoding="utf-8")

    def test_production_requests_selection_and_readiness(self):
        compiler = os.environ.get("CXX") or next(
            (path for name in ("cl", "c++", "clang++", "g++") if (path := shutil.which(name))), None)
        if not compiler:
            self.skipTest("A C++17 compiler is required")
        composite = block(self.composite, "FidelityFX::UpscaleResult Upscaling::DispatchFoveatedVendorEyeComposite(")
        submit_dispatch = block(self.composite, "FidelityFX::UpscaleResult Upscaling::DispatchSubmitStageFoveatedVendorEye(")
        borrow = block(self.composite, "ID3D11ShaderResourceView* Upscaling::BorrowPeripheryTAADepth(")
        self.assertIn("if (!peripheryDepth)", composite)
        self.assertIn("if (!BorrowPeripheryTAADepth(", submit_dispatch)
        driver = r'''
#include <array>
#include <cstdint>
#include <iostream>
#include <stdexcept>
using uint = unsigned;
struct D3D11_BOX { uint left, top, front, right, bottom, back; };
struct ID3D11ShaderResourceView {};
struct ID3D11UnorderedAccessView {};
struct Resource {};
template<class T> struct Pointer { T* value = nullptr; T* get() const { return value; } explicit operator bool() const { return value; } };
constexpr uint DXGI_FORMAT_R32_FLOAT = 41;
struct Texture2D {
    Resource image;
    ID3D11ShaderResourceView view;
    ID3D11UnorderedAccessView output;
    struct {
        uint Format = DXGI_FORMAT_R32_FLOAT, Width = 100, Height = 80, MipLevels = 1, ArraySize = 1;
        struct { uint Count = 1; } SampleDesc;
    } desc;
    Pointer<Resource> resource{&image};
    Pointer<ID3D11ShaderResourceView> srv{&view};
    Pointer<ID3D11UnorderedAccessView> uav{&output};
};
enum class UpscaleMethod { kNONE, kTAA, kFSR, kDLSS };
struct Context {
    uint copies = 0, unbinds = 0;
    void CopySubresourceRegion(Resource*, uint, uint, uint, uint, Resource*, uint, const D3D11_BOX*) { ++copies; }
    void CSSetUnorderedAccessViews(uint, uint, ID3D11UnorderedAccessView* const*, const uint*) { ++unbinds; }
};
void Require(bool condition, const char* message) { if (!condition) throw std::runtime_error(message); }
VALIDATION
bool MainRequestsRaw(UpscaleMethod a_upscaleMethod, bool usePeripheryTAA, bool visualizeMask) {
    (void)usePeripheryTAA;
    MAIN_REQUEST
    return copyDepthInput;
}
bool SubmitRequestsRaw(UpscaleMethod upscaleMethod, bool taa, bool foveatedRequested) {
    (void)taa; (void)foveatedRequested;
    SUBMIT_REQUEST
    return submitStageNeedsRawDepthInput;
}
struct Fixture {
    Texture2D fsr[2], dlss[2];
    struct Owned { Texture2D* value; Texture2D* get() const { return value; } Texture2D* operator->() const { return value; } };
    std::array<Owned, 2> vrIntermediateLinearDepth{{{&fsr[0]}, {&fsr[1]}}};
    std::array<Owned, 2> vrIntermediateDepth{{{&dlss[0]}, {&dlss[1]}}};
    BORROW_DEPTH
    ID3D11ShaderResourceView* Select(UpscaleMethod a_upscaleMethod, uint eyeIndex, bool taa, bool submit) {
        struct { uint inputWidthPerEye = 40, inputHeight = 30; } params;
        const uint inputWidthPerEye = params.inputWidthPerEye, inputHeight = params.inputHeight;
        if (!taa) return nullptr;
        if (submit) return SUBMIT_SELECT;
        ID3D11ShaderResourceView* peripheryDepth = nullptr;
        COMPOSITE_SELECT
        return peripheryDepth;
    }
    uint MainDepthCopies(UpscaleMethod runtimeMethod, bool copyDepthInput) {
        Context storage; auto* context = &storage;
        const uint eyeWidthIn = 40, eyeHeightIn = 30;
        MAIN_COPY_GATE
        for (uint i = 0; i < 2; ++i) { MAIN_COPY }
        return storage.copies;
    }
    uint SubmitDepthCopies(UpscaleMethod upscaleMethod, bool copyDepthInput) {
        Context storage; auto* context = &storage;
        const uint inputMinX = 5, inputMinY = 3, inputMaxX = 30, inputMaxY = 22;
        for (uint eye = 0; eye < 2; ++eye) { SUBMIT_COPY }
        Require(storage.unbinds == storage.copies, "Copy path lost typed UAV unbind");
        return storage.copies;
    }
};
int main() {
    try {
        Fixture fixture;
        for (auto method : {UpscaleMethod::kFSR, UpscaleMethod::kDLSS})
            for (bool taa : {false, true})
                for (bool fov : {false, true}) {
                    const bool mainRaw = MainRequestsRaw(method, taa, false);
                    const bool submitRaw = SubmitRequestsRaw(method, taa, fov);
                    Require(mainRaw == (method == UpscaleMethod::kDLSS) && submitRaw == mainRaw, "Main/submit raw-depth requests disagree");
                    Require(!MainRequestsRaw(method, taa, true), "Visualization requested unused depth");
                    Require(fixture.MainDepthCopies(method, mainRaw) == 0 && fixture.SubmitDepthCopies(method, submitRaw) == 0,
                        "FSR periphery still duplicates its typed producer");
                    for (uint eye : {0u, 1u})
                        for (bool submit : {false, true}) {
                            auto* selected = fixture.Select(method, eye, taa, submit);
                            auto* expected = method == UpscaleMethod::kFSR ? fixture.fsr[eye].srv.get() : fixture.dlss[eye].srv.get();
                            Require(selected == (taa ? expected : nullptr), "TAA borrowed the wrong eye/provider depth");
                        }
                }
        for (bool submit : {false, true}) {
            Require(!fixture.Select(UpscaleMethod::kTAA, 0, true, submit) &&
                !fixture.Select(UpscaleMethod::kNONE, 0, true, submit) &&
                !fixture.Select(UpscaleMethod::kFSR, 2, true, submit), "Invalid eye or provider borrowed depth");
        }
        // Explicit callers retain the existing optional-copy contract.
        Require(fixture.MainDepthCopies(UpscaleMethod::kFSR, true) == 2 &&
            fixture.SubmitDepthCopies(UpscaleMethod::kFSR, true) == 2, "Explicit copy compatibility was removed");
        for (auto method : {UpscaleMethod::kFSR, UpscaleMethod::kDLSS})
            for (uint eye : {0u, 1u})
                for (bool submit : {false, true}) {
                    auto& selected = method == UpscaleMethod::kFSR ? fixture.fsr[eye] : fixture.dlss[eye];
                    const auto desc = selected.desc;
                    const auto reject = [&] { Require(!fixture.Select(method, eye, true, submit), "Invalid typed depth was borrowed"); };
                    selected.desc.Format = 0; reject(); selected.desc = desc;
                    selected.desc.Width = 39; reject(); selected.desc = desc;
                    selected.desc.Height = 29; reject(); selected.desc = desc;
                    selected.desc.ArraySize = 2; reject(); selected.desc = desc;
                    selected.desc.MipLevels = 2; reject(); selected.desc = desc;
                    selected.desc.SampleDesc.Count = 2; reject(); selected.desc = desc;
                    selected.resource.value = nullptr; reject(); selected.resource.value = &selected.image;
                    selected.srv.value = nullptr; reject(); selected.srv.value = &selected.view;
                    selected.uav.value = nullptr; reject(); selected.uav.value = &selected.output;
                    Require(fixture.Select(method, eye, true, submit) == &selected.view, "Depth did not recover after recreation");
                }
        std::cout << "PASS: main/submit FSR and DLSS depth requests, eye selection and typed readiness\n";
    } catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
}
'''
        expressions = {
            "VALIDATION": block(self.resources, "bool IsVRDepthEncodeTargetValid("),
            "MAIN_REQUEST": assignment(self.composite, "const bool copyDepthInput ="),
            "SUBMIT_REQUEST": assignment(self.submit, "const bool submitStageNeedsRawDepthInput ="),
            "BORROW_DEPTH": borrow.replace("Upscaling::", ""),
            "COMPOSITE_SELECT": assignment(composite, "peripheryDepth = BorrowPeripheryTAADepth"),
            "SUBMIT_SELECT": re.search(r"BorrowPeripheryTAADepth\([^)]+\)", submit_dispatch).group(),
            "MAIN_COPY_GATE": assignment(self.resources, "const bool copyEncodedFSRDepth ="),
            "MAIN_COPY": block(self.resources, "if (copyEncodedFSRDepth)"),
            "SUBMIT_COPY": block(self.inputs, "if (copyDepthInput && upscaleMethod == UpscaleMethod::kFSR)"),
        }
        for token, value in expressions.items():
            driver = driver.replace(token, value)
        with tempfile.TemporaryDirectory() as directory:
            cpp = Path(directory) / "depth.cpp"
            binary = Path(directory) / ("depth.exe" if os.name == "nt" else "depth")
            cpp.write_text(driver, encoding="utf-8")
            if Path(compiler).name.lower() in ("cl", "cl.exe"):
                command = [compiler, "/nologo", "/std:c++17", "/EHsc", str(cpp), f"/Fe:{binary}"]
            else:
                command = [compiler, "-std=c++17", "-Wall", "-Wextra", str(cpp), "-o", str(binary)]
            result = subprocess.run(command, cwd=directory, text=True, capture_output=True, timeout=60)
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
            result = subprocess.run([str(binary)], text=True, capture_output=True, timeout=10)
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
            print(result.stdout.strip())

    def test_producer_and_sampling_contracts(self):
        prepare = block(self.resources, "bool Upscaling::PreparePerEyeInputs(")
        encode = block(self.inputs, "bool Upscaling::EncodeSubmitStageVRInputs(")
        main = block((ROOT / "src/Features/Upscaling.cpp").read_text(encoding="utf-8"), "void Upscaling::Upscale()")
        for producer in (main, encode):
            self.assertIn("GetEncodeTexturesCS(upscaleMethod)", producer)
            self.assertIn("EnsureVRIntermediateTextures(upscaleMethod,", producer)
        self.assertIn("const auto runtimeMethod = runtimeResolutionPlan.upscaleMethod", prepare)
        for producer in (prepare, encode):
            self.assertLess(producer.index("HasQuarantinedVRGuideInputs()"), producer.index("context->CopySubresourceRegion("))
            self.assertIn("AreActiveVRIntermediateTexturesCompatible(", producer)
            self.assertIn("contractGeneration", producer)
        self.assertIn("GetFoveatedEncodeRegions(", encode)
        self.assertIn("dispatchEyeEncode(eye, regions[eye].minX, regions[eye].minY, regions[eye].maxX, regions[eye].maxY)", encode)
        composite = block(self.composite, "FidelityFX::UpscaleResult Upscaling::DispatchFoveatedVendorEyeComposite(")
        dispatch = block(composite, "auto dispatchPeripheryTAA =")
        self.assertIn("peripheryDepth,", dispatch)
        self.assertNotIn("vrIntermediateDepth[", dispatch)
        self.assertIn("params.inputWidthPerEye", dispatch)
        self.assertIn("params.inputHeight", dispatch)
        shader = (ROOT / "features/Upscaling/Shaders/Upscaling/EncodeTexturesCS.hlsl").read_text(encoding="utf-8")
        self.assertIn("DepthOutput[outputPos] = depth;", shader)
        without_load = re.sub(r"\bfloat\s+depth\s*=[^;]*;", "", shader)
        self.assertNotRegex(without_load, r"\bdepth\s*(?:[+*/-]?=)(?!=)")
        taa = (ROOT / "features/Upscaling/Shaders/Upscaling/PeripheryTAACS.hlsl").read_text(encoding="utf-8")
        depth_load = block(taa, "float LoadDepthClamped(")
        self.assertIn("int2(InputDim) - 1", depth_load)
        self.assertIn("CurrentDepth.Load(int3(clamped, 0))", depth_load)


if __name__ == "__main__":
    unittest.main()
