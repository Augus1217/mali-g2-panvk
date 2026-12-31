#!/usr/bin/env python3

import argparse
import hashlib
import json
from pathlib import Path
import shutil
import subprocess
import tempfile


def sha256(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def run(command):
    subprocess.run([str(item) for item in command], check=True)


def version(command):
    return subprocess.check_output(command, text=True).strip().splitlines()[0]


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--dxc", default="dxc")
    parser.add_argument("--spirv-val", default="spirv-val")
    parser.add_argument("--cmake", default="cmake")
    parser.add_argument("--jobs", type=int, default=4)
    parser.add_argument("--check", action="store_true")
    args = parser.parse_args()
    source = Path(__file__).resolve().parent
    output = source.parent / "spv.h"
    manifest_path = source / "manifest.json"
    dxc = shutil.which(args.dxc)
    validator = shutil.which(args.spirv_val)
    if not dxc or not validator:
        parser.error("dxc and spirv-val must be executable")
    with tempfile.TemporaryDirectory(prefix="frayxel-shaders-") as temp:
        build = Path(temp)
        run([args.cmake, "-S", source, "-B", build,
             f"-DDXC={dxc}", f"-DVALIDATOR={validator}"])
        run([args.cmake, "--build", build, "--parallel", args.jobs])
        binaries = sorted(build.glob("*.spv"))
        if len(binaries) != 45:
            raise RuntimeError(f"Expected 45 kernels, found {len(binaries)}")
        manifest = {
            "upstream": "https://github.com/shiquc/Frayxel-Frame-Generation",
            "commit": "95fecdcc826d6d46037a4f56fc64ea6f2c8f5886",
            "target": "vulkan1.1",
            "dxc": version([dxc, "--version"]),
            "spirv_val": version([validator, "--version"]),
            "sources": {path.name: sha256(path) for path in sorted(source.iterdir())
                        if path.suffix in (".hlsl", ".cmake") or path.name == "CMakeLists.txt"},
            "kernels": {path.name: sha256(path) for path in binaries},
            "spv.h": sha256(build / "spv.h"),
        }
        if args.check:
            if output.read_bytes() != (build / "spv.h").read_bytes():
                raise RuntimeError("spv.h differs from the generated header")
            expected = json.loads(manifest_path.read_text())
            for key in ("sources", "kernels", "spv.h"):
                if manifest[key] != expected[key]:
                    raise RuntimeError(f"Manifest {key} differs")
            print(f"Verified {len(binaries)} kernels and spv.h")
        else:
            shutil.copyfile(build / "spv.h", output)
            manifest_path.write_text(json.dumps(manifest, indent=2) + "\n", encoding="utf-8")
            print(f"Generated {len(binaries)} kernels into {output}")


if __name__ == "__main__":
    main()
