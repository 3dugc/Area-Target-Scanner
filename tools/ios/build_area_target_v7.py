#!/usr/bin/env python3
"""Build a private iOS framework. Its OpenCV allocator and ORB variant stay isolated."""
import argparse
from concurrent.futures import ThreadPoolExecutor
import fcntl
import hashlib
import json
import os
from pathlib import Path
import plistlib
import re
import shutil
import tempfile

from build_area_target_native import (ROOT, digest, framework_sdk_info, license_resources,
                                      opencv_dependency, run, verify_license_resources)

V7 = ROOT / "ios_v7"
SHARED = ROOT / "native_visual_localizer" / "src"
MODEL = V7 / "XFeat640FP32.mlpackage"
NAME = "AreaTargetV7"
PINS = {
    "Manifest.json": "da05ebbbd767af00fe780c098b4d61e62afa7d8fbf7cf75a4e0f9c4f8f4f2880",
    "Data/com.apple.CoreML/model.mlmodel": "f62d637736740a1d2be3dfbd7358682a9288cc87ff99b10fb260636160a13581",
    "Data/com.apple.CoreML/weights/weight.bin": "d0146c6c332069d374e2c08f9ee6adbca637a8c93f379552b53412e38f590202",
}


def tree(folder):
    return {p.relative_to(folder).as_posix(): digest(p) for p in sorted(folder.rglob("*"))
            if p.is_file() and p.name != ".DS_Store"}


def verify(folder, platform, symbols, resources):
    binary = folder / NAME
    public = set(run(["xcrun", "nm", "-gjU", binary]).split())
    if public != set(symbols) or run(["lipo", "-archs", binary]).strip() != "arm64":
        raise ValueError("v7 ABI or architecture mismatch: " + str(public ^ set(symbols)))
    expected = "IOSSIMULATOR" if platform == "iphonesimulator" else "IOS"
    load = run(["xcrun", "vtool", "-show-build", binary])
    if not re.search(r"platform\s+" + expected + r"\s", load) or "minos 16.0" not in load:
        raise ValueError("v7 deployment target mismatch")
    if not (folder / "XFeat640FP32.mlmodelc" / "coremldata.bin").is_file():
        raise ValueError("missing v7 model")
    verify_license_resources(folder, resources)


def build(cache, platform, jobs, opencv):
    if tree(MODEL) != PINS or digest(V7 / "XFeat-LICENSE.txt") != "c71d239df91726fc519c6eb72d318ec65820627232b2f796219e87dcf35d0ab4":
        raise ValueError("unexpected XFeat model or license")
    libraries, flags, cv, _ = opencv_dependency(cache, platform, jobs, opencv)
    sdk = run(["xcrun", "--sdk", platform, "--show-sdk-path"]).strip()
    compiler = run(["xcrun", "--sdk", platform, "--find", "clang++"]).strip()
    target = "arm64-apple-ios16.0" + ("-simulator" if platform == "iphonesimulator" else "")
    info = framework_sdk_info(platform, sdk)
    header = V7 / (NAME + ".h")
    symbols = sorted(set("_" + s for s in re.findall(r"\b(atv7_\w+)\(", header.read_text())))
    if not symbols:
        raise ValueError("empty v7 ABI")
    sources = [SHARED / "pose_contract.cpp", *sorted((V7 / "orb").glob("*.cpp"))]
    sources += [V7 / "core" / s for s in ("OrbAccess.cpp", "XRoute.cpp", "incremental.cpp", "project.cpp",
        "PoseFilter07.cpp", "LandmarkWindow.cpp", "XFeatTile.cpp", "XFeatCoreML.mm")]
    sources.extend(sorted(V7.glob("*.cpp")))
    sources.extend(sorted(V7.glob("*.mm")))
    resources = license_resources()
    for name in ("XFeat-LICENSE.txt", "XFeat-NOTICE.txt"):
        resources[name] = (V7 / name).read_bytes()
    signature = [target, sdk, info, cv, digest(Path(__file__)), tree(V7), tree(SHARED),
                 {k: hashlib.sha256(v).hexdigest() for k,v in resources.items()}]
    key = hashlib.sha256(json.dumps(signature, sort_keys=True).encode()).hexdigest()
    build_dir = cache / "v7" / key / platform
    out = build_dir / (NAME + ".framework")
    receipt = build_dir / "verified.json"
    if receipt.is_file() and tree(out) == json.loads(receipt.read_text()):
        verify(out, platform, symbols, resources)
        return out
    if out.exists():
        shutil.rmtree(out)
    out.mkdir(parents=True)
    common = [compiler, "-target", target, "-isysroot", sdk, "-std=c++17", "-O3", "-DNDEBUG",
              "-fvisibility=hidden", "-fvisibility-inlines-hidden", "-fPIC", "-I", V7 / "core",
              "-I", V7 / "orb", "-I", SHARED, *flags]

    def compile_one(p):
        obj = build_dir / (p.stem + ".o")
        args = ["-fobjc-arc"] if p.suffix == ".mm" else []
        if p.name == "XFeatCoreML.mm":
            args += ["-DXFEAT_OUTPUT_BACKING"]
        elif p.parent in (V7, V7 / "core"):
            args += ["-ffp-contract=off"]
        run([*common, *args, "-c", p, "-o", obj], log=obj.with_suffix(".log"))
        return obj

    with ThreadPoolExecutor(max_workers=jobs) as pool:
        objects = list(pool.map(compile_one, sources))
    exports = build_dir / "exports.txt"
    exports.write_text("".join(name + "\n" for name in symbols))
    frameworks = "Foundation UIKit CoreML Accelerate CoreGraphics CoreMedia CoreVideo AVFoundation ImageIO".split()
    run([*common, "-dynamiclib", *objects, *libraries, "-o", out / NAME,
         "-Wl,-install_name,@rpath/AreaTargetV7.framework/AreaTargetV7",
         "-Wl,-exported_symbols_list," + str(exports), "-Wl,-twolevel_namespace", "-Wl,-dead_strip",
         *[item for lib in frameworks for item in ("-framework", lib)], "-lz", "-lsqlite3", "-lc++"],
        log=build_dir / "link.log")
    (out / "Headers").mkdir()
    (out / "Modules").mkdir()
    shutil.copy2(header, out / "Headers" / header.name)
    (out / "Modules/module.modulemap").write_text(
        'framework module AreaTargetV7 {\n  umbrella header "AreaTargetV7.h"\n  export *\n}\n')
    info.update(CFBundleExecutable=NAME, CFBundleIdentifier="com.areatarget.v7", CFBundleName=NAME,
                CFBundlePackageType="FMWK", CFBundleVersion="1", CFBundleShortVersionString="1.0",
                MinimumOSVersion="16.0", CFBundleSupportedPlatforms=[
                    "iPhoneOS" if platform == "iphoneos" else "iPhoneSimulator"])
    (out / "Info.plist").write_bytes(plistlib.dumps(info, fmt=plistlib.FMT_BINARY))
    for name, content in resources.items():
        (out / name).write_bytes(content)
    run(["xcrun", "coremlcompiler", "compile", MODEL, out], log=build_dir / "model.log")
    verify(out, platform, symbols, resources)
    receipt.write_text(json.dumps(tree(out), sort_keys=True))
    return out


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("--platform", required=True, choices=["iphoneos", "iphonesimulator"])
    parser.add_argument("--output-dir", type=Path, required=True)
    parser.add_argument("--jobs", type=int, default=3)
    parser.add_argument("--cache-dir", type=Path, default=Path(os.environ.get(
        "AREA_TARGET_NATIVE_CACHE", ROOT / "build/opencv5-unification/native-apple")))
    args = parser.parse_args()
    args.cache_dir.mkdir(parents=True, exist_ok=True)
    args.output_dir.mkdir(parents=True, exist_ok=True)
    with (args.cache_dir / ("build-" + args.platform + ".lock")).open("w") as lock:
        fcntl.flock(lock, fcntl.LOCK_EX)
        source = build(args.cache_dir, args.platform, args.jobs, os.environ.get("AREA_TARGET_OPENCV_FRAMEWORK") or None)
        destination = args.output_dir / source.name
        if tree(source) != tree(destination):
            with tempfile.TemporaryDirectory(dir=args.output_dir) as tmp:
                staged = Path(tmp) / source.name
                shutil.copytree(source, staged)
                if destination.exists():
                    shutil.rmtree(destination)
                staged.rename(destination)
