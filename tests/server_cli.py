"""Compare one headless server session with reopened offline Voyage commands."""

import os
from pathlib import Path
import subprocess
import sys
import tempfile


SERVER, OFFLINE = sys.argv[1:]
ENV = {key: value for key, value in os.environ.items() if key not in ("DISPLAY", "WAYLAND_DISPLAY")}
SORTIES = (
    "venture", "mine", "lose", "recover", "salvage", "sell",
    "venture", "mine", "defeat", "sell",
    "venture", "mine", "lose", "recover", "salvage", "sell",
    "venture", "mine", "defeat", "sell",
)
STEPS = [*enumerate(("learn", "join", *SORTIES)), (5, "recover"), (7, "sell")]


def require(condition, detail):
    if not condition:
        raise AssertionError(detail)


def call(exe, directory, *arguments, code=0):
    result = subprocess.run([exe, directory, *map(str, arguments)], env=ENV,
                            capture_output=True, text=True, timeout=20, check=False)
    require(result.returncode == code, (arguments, result.returncode, result.stdout, result.stderr))
    return result.stdout, result.stderr


def full_charter():
    with tempfile.TemporaryDirectory(prefix="ngen-server-") as workspace:
        offline = Path(workspace) / "offline"
        server = Path(workspace) / "server"
        offline.mkdir(mode=0o700)
        server.mkdir(mode=0o700)
        start, _ = call(OFFLINE, offline, "status")
        results = [call(OFFLINE, offline, "step", *step)[0] for step in STEPS]
        batch = [part for step in STEPS for part in step]
        played, _ = call(SERVER, server, "batch", *batch)
        require(played == start + "".join(results), (played, results))
        require(played.count("native_arrival=") == 8, played)
        require("receipt=6\nrevision=22 " in played and "receipt=8\nrevision=22 " in played, played)
        final, _ = call(OFFLINE, offline, "status")
        require("revision=22 vessel=3 credits=66 cargo=0 wreck=0 deposit=0 completed=4" in final,
                final)
        require("committed_system=protected" in final and "deposit is exhausted" in final, final)
        restored, _ = call(SERVER, server, "status")
        require(restored == final, (restored, final))
        save = server / "ngen-voyage.save"
        before = save.read_bytes()
        require(before == (offline / "ngen-voyage.save").read_bytes(),
                "session and reopen-per-command saves differ")
        stat = save.stat()
        replay, _ = call(SERVER, server, "batch", 5, "recover", 7, "sell")
        require(replay == final + "receipt=6\n" + final + "receipt=8\n" + final, replay)
        current = save.stat()
        require(save.read_bytes() == before and (stat.st_ino, stat.st_mtime_ns) ==
                (current.st_ino, current.st_mtime_ns), "replaying historical commands rewrote the save")


def rejection():
    with tempfile.TemporaryDirectory(prefix="ngen-server-guard-") as directory:
        _, error = call(SERVER, directory, "batch", 0, "learn", 1, "unknown", code=1)
        require(error == "invalid_command\n", error)
        require(not any(Path(directory).iterdir()), "an invalid batch touched the save directory")
        _, error = call(SERVER, directory, "batch", *([0, "learn"] * 65), code=2)
        require("usage:" in error and not any(Path(directory).iterdir()), error)
        output, error = call(SERVER, directory, "batch", 0, "learn", 1, "venture", 1, "join", code=1)
        require(error == "wrong_stage\n" and output.count("receipt=") == 1, (output, error))
        state, _ = call(SERVER, directory, "status")
        require("revision=1 vessel=1 credits=10" in state, state)
        resumed, _ = call(SERVER, directory, "batch", 1, "join")
        require("receipt=2\nrevision=2" in resumed, resumed)


if __name__ == "__main__":
    full_charter()
    rejection()
