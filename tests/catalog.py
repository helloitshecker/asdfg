"""Exercise the installed CLI protocol against a private catalog and runtime."""
import json
import os
from pathlib import Path
import sqlite3
import subprocess
import sys
import tempfile
import time
import wave

binary = sys.argv[1]
with tempfile.TemporaryDirectory() as temp:
    root = Path(temp)
    env = dict(os.environ, XDG_RUNTIME_DIR=temp, XDG_DATA_HOME=temp,
               XDG_CONFIG_HOME=str(root / "config"), XDG_STATE_HOME=temp,
               XDG_CACHE_HOME=temp, DBUS_SESSION_BUS_ADDRESS="unix:path=/nonexistent")

    def run(*args):
        return subprocess.check_output([binary, *args], env=env, text=True, timeout=10)

    music = root / "music"
    music.mkdir()
    song = music / "Silver Lake.wav"
    with wave.open(str(song), "wb") as stream:
        stream.setparams((1, 2, 44100, 0, "NONE", ""))
        stream.writeframes(bytes(44100 * 2))
    try:
        run("library", "scan", str(music))
        run("daemon", "start")
        for attempt in range(40):
            if "Silver Lake.wav" in run("library", "Silver"):
                break
            time.sleep(.025)
        else:
            raise AssertionError("track missing from full-text search")
        added = music / "Second Wind.wav"
        with wave.open(str(added), "wb") as stream:
            stream.setparams((1, 2, 44100, 0, "NONE", ""))
            stream.writeframes(bytes(44100 * 2))
        for attempt in range(80):
            if "Second Wind" in run("library", "Second"):
                break
            time.sleep(.05)
        else:
            raise AssertionError("inotify did not trigger an incremental scan")
        run("add", str(song))
        added = music / "Second Wind.wav"
        with wave.open(str(added), "wb") as stream:
            stream.setparams((1, 2, 44100, 0, "NONE", ""))
            stream.writeframes(bytes(44100 * 2))
        for attempt in range(80):
            if "Second Wind" in run("library", "Second"):
                break
            time.sleep(.05)
        else:
            raise AssertionError("inotify did not trigger an incremental scan")
        run("add", str(song))
        assert run("queue").count("Silver Lake.wav") == 2
        run("volume", "37")
        run("background", "on")
        run("daemon", "stop")
        assert json.loads(run("status", "--json"))["volume"] == 37
        assert run("queue").count("Silver Lake.wav") == 2
        run("playlist", "create", "Test Set")
        assert "Test Set" in run("playlist", "list")
        run("queue", "clear")
        assert not run("queue")
        run("library", "scan", str(music))
        run("daemon", "stop")
        with sqlite3.connect(root / "asdfg/library.sqlite3") as db:
            assert db.execute("SELECT count(*) FROM tracks").fetchone() == (2,)
            assert db.execute("PRAGMA integrity_check").fetchone() == ("ok",)
            assert db.execute("SELECT count(*) FROM playlists").fetchone() == (1,)
    finally:
        subprocess.run([binary, "daemon", "stop"], env=env, capture_output=True)
