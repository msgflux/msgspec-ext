"""Build native wheels only when explicitly requested by the release job."""

import os
import subprocess
import sys
import sysconfig
from pathlib import Path
from tempfile import TemporaryDirectory

from hatchling.builders.hooks.plugin.interface import BuildHookInterface


class NativeWheel(BuildHookInterface):
    def initialize(self, version, build_data):
        """Leave the default universal wheel and editable installs untouched."""
        if os.environ.get("MSGSPEC_EXT_NATIVE") != "1" or version == "editable":
            return
        if sys.implementation.name != "cpython" or not sys.platform.startswith("linux"):
            raise RuntimeError("Native builds require Linux CPython")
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
