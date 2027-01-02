"""Build wheels with native guards on supported targets."""

import os
import platform
import subprocess
import sys
import sysconfig
from pathlib import Path
from tempfile import TemporaryDirectory

from hatchling.builders.hooks.plugin.interface import BuildHookInterface

# Native wheels are built and tested for these targets. Other platforms keep
# the universal wheel until native wheels are built and tested there too.
# macOS, Windows, and Linux ARM64 are explicit pure-Python packaging targets.
PACKAGING_TARGETS = {
    ("linux", "x86_64"): "native",
    ("linux", "aarch64"): "pure",
    ("darwin", "x86_64"): "pure",
    ("darwin", "aarch64"): "pure",
    ("win32", "x86_64"): "pure",
    ("win32", "aarch64"): "pure",
}


def _wheel_target() -> tuple[str, str]:
    machine = platform.machine().lower()
    if machine == "amd64":
        machine = "x86_64"
    elif machine == "arm64":
        machine = "aarch64"
    return sys.platform, machine


class NativeWheel(BuildHookInterface):
    def initialize(self, version, build_data):
        """Compile native guards by default for supported wheel targets."""
        if version == "editable" or self.target_name != "wheel":
            return
        target = _wheel_target()
        native_required = os.environ.get("MSGSPEC_EXT_NATIVE") == "1"
        pure_required = os.environ.get("MSGSPEC_EXT_PURE") == "1"
        if native_required and pure_required:
            raise RuntimeError(
                "MSGSPEC_EXT_NATIVE and MSGSPEC_EXT_PURE cannot be combined"
            )
        if pure_required:
            return
        mode = PACKAGING_TARGETS.get(target, "pure")
        if mode == "native" and sys.implementation.name == "cpython":
            self._build(build_data)
            return
        if native_required:
            raise RuntimeError(
                f"Native builds are not supported for {target[0]}-{target[1]} "
                f"with {sys.implementation.name}"
            )

    def _build(self, build_data):
        self.work = TemporaryDirectory()
        name = "json_guard" + sysconfig.get_config_var("EXT_SUFFIX")
        output = Path(self.work.name) / name
        subprocess.run(  # noqa: S603
            [
                "/usr/bin/gcc",
                "-O3",
                "-fPIC",
                "-shared",
                "-Wall",
                "-I" + sysconfig.get_path("include"),
                "native/json_guard.c",
                "-o",
                output,
            ],
            check=True,
        )
        # SQLite supplies its own API table at load time. Do not link a
        # second SQLite runtime into the application.
        guard = Path(self.work.name) / "msgspec_guard.so"
        subprocess.run(  # noqa: S603
            [
                "/usr/bin/gcc",
                "-O3",
                "-fPIC",
                "-shared",
                "-Wall",
                "native/sqlite_guard.c",
                "-o",
                guard,
            ],
            check=True,
        )
        build_data["force_include"][str(guard)] = "msgspec_ext/msgspec_guard.so"
        build_data["pure_python"] = False
        build_data["infer_tag"] = True
        build_data["force_include"][str(output)] = "msgspec_ext/" + name

    def finalize(self, version, build_data, artifact_path):  # noqa: ARG002
        """Remove temporary object files after packing the wheel."""
        if hasattr(self, "work"):
            self.work.cleanup()
