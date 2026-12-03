"""Verify the installed SDK from independent CMake projects, without a display."""

import argparse
import os
from pathlib import Path
import shutil
import subprocess
import tempfile


FIXTURE = Path(__file__).resolve().with_name("sdk_consumer")


def run(*args, env=None):
    subprocess.run(args, check=True, timeout=90, env=env)


def verify(build, toolchain, preset, renderer, flight, multiplayer):
    configuration = "Release" if preset == "release" else "Debug"
    if not toolchain.is_file():
        raise ValueError(f"Missing locked build toolchain: {toolchain}")
    cache_key = "CMAKE_PROJECT_VERSION:STATIC="
    version = next((line.removeprefix(cache_key)
                    for line in (build / "CMakeCache.txt").read_text().splitlines()
                    if line.startswith(cache_key)), None)
    if not version:
        raise ValueError("Producer did not record an SDK version")
    with tempfile.TemporaryDirectory(prefix="sdk-consumer-", dir=build) as scratch:
        workspace = Path(scratch)
        staging = workspace / "installed"
        run("cmake", "--install", build, "--config", configuration, "--prefix", staging)
        prefix = staging.rename(workspace / "relocated SDK")
        if not (prefix / "share/doc/ngen/LICENSE").is_file():
            raise ValueError("SDK prefix is missing the project license")
        includes = prefix / "include/ngen"
        for path in includes.rglob("*"):
            if path.is_file() and (path.suffix != ".hpp" or path.stem.endswith("_internal")):
                raise ValueError(f"Unexpected installed header-tree entry: {path.relative_to(includes)}")
        if renderer and not (prefix / "share/doc/ngen/licenses/vma.txt").is_file():
            raise ValueError("The renderer prefix is missing the embedded VMA notice")
        if multiplayer and not (prefix / "share/doc/ngen/licenses/gamenetworkingsockets.txt").is_file():
            raise ValueError("The Multiplayer prefix is missing the GNS notice")
        for private in ("physics", "flight", "travel", "quests", "Jolt", "server", "client", "steam"):
            if (includes / private).exists():
                raise ValueError(f"SDK installed a private header tree: {private}")
        if (includes / "net/transport/native_identity.hpp").exists():
            raise ValueError("SDK installed the private GNS identity adapter")

        source = shutil.copytree(FIXTURE, workspace / "consumer source")
        configure = ("cmake", "-S", source, "-G", "Ninja", f"-DCMAKE_BUILD_TYPE={configuration}",
                     f"-DCMAKE_TOOLCHAIN_FILE={toolchain}", f"-DSDK_PREFIX={prefix}",
                     f"-DSDK_VERSION={version}")
        env = os.environ.copy()
        for key in ("DISPLAY", "WAYLAND_DISPLAY"):
            env.pop(key, None)
        if preset == "asan":
            env.update(ASAN_OPTIONS="detect_leaks=1:halt_on_error=1",
                       UBSAN_OPTIONS="halt_on_error=1:print_stacktrace=1")
        elif preset == "tsan":
            env["TSAN_OPTIONS"] = "halt_on_error=1"
        for name, enabled in (("headless", True), ("renderer", renderer), ("flight", flight),
                              ("multiplayer", multiplayer)):
            if not enabled:
                continue
            consumer = workspace / name
            flags = () if name == "headless" else (f"-DWITH_{name.upper()}=ON",)
            run(*configure, "-B", consumer, *flags)
            run("cmake", "--build", consumer, "--parallel", "2")
            run("ctest", "--test-dir", consumer, "--output-on-failure", "--no-tests=error", env=env)
        for component, enabled in (("Renderer", renderer), ("Flight", flight), ("Multiplayer", multiplayer)):
            if enabled:
                continue
            result = subprocess.run((*configure, "-B", workspace / f"missing-{component.lower()}",
                                     f"-DWITH_{component.upper()}=ON"),
                                    capture_output=True, text=True, timeout=90)
            diagnostic = f"This SDK prefix has no {component} component"
            if result.returncode == 0 or diagnostic not in result.stderr:
                raise ValueError(f"Expected: {diagnostic}\n{result.stdout}{result.stderr}")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("build", type=Path)
    parser.add_argument("preset", choices=("debug", "release", "asan", "tsan"))
    parser.add_argument("--renderer", action="store_true")
    parser.add_argument("--flight", action="store_true")
    parser.add_argument("--multiplayer", action="store_true")
    parser.add_argument("--toolchain", type=Path)
    args = parser.parse_args()
    build = args.build.resolve()
    toolchain = args.toolchain or build / "conan_toolchain.cmake"
    verify(build, toolchain.resolve(), args.preset, args.renderer, args.flight, args.multiplayer)


if __name__ == "__main__":
    main()
