"""Runs a test suite on Windows: windows.py SUITE.py PROGRAM.exe [ARGUMENT...]

The suites are written for Unix. This maps the home folder of a test to the folders that Windows
uses, and skips tests that need something that Windows does not have. Each skip gives its reason.
"""

import ctypes
import importlib
import io
import msvcrt
import os
import pathlib
import runpy
import select
import shutil
import signal
import subprocess
import sys
import time
import types
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[2]
SYSTEM = {
    name: os.environ[name]
    for name in ("SystemRoot", "TEMP", "TMP")
    if name in os.environ
}

# Git for Windows ships a ucrt64 pdftotext.EXE that fails under Environment::Minimal stdin.
# Built-in zpdf extraction is tested natively across all Windows suites.
_which = shutil.which
shutil.which = lambda cmd, *a, **kw: (
    None if cmd == "pdftotext" else _which(cmd, *a, **kw)
)


def missing(what):
    def refuse(*_, **__):
        raise unittest.SkipTest(f"Windows has no {what}")

    return refuse


class Missing(types.ModuleType):
    def __getattr__(self, name):
        if name.startswith("__"):
            raise AttributeError(name)
        return missing(self.__name__) if name.islower() else 0


for name in ("fcntl", "pty", "termios", "resource"):
    sys.modules[name] = Missing(name)
os.geteuid = lambda: 0
os.getppid = os.getpid  # Wine has no way to ask for the parent.


def environment(env):
    env = {key: str(value) for key, value in env.items()}
    if home := env.get("HOME"):
        env.setdefault("USERPROFILE", home)
        # The suites look for files where Unix keeps them. platform.cpp checks the real default.
        env.setdefault("XDG_DATA_HOME", os.path.join(home, ".local", "share"))
        env.setdefault("XDG_CONFIG_HOME", os.path.join(home, ".config"))
        env.setdefault("LOCALAPPDATA", os.path.join(home, "AppData", "Local"))
    if pdftotext := env.get("PAPERBRIDGE_PDFTOTEXT"):
        tool_dir = os.path.dirname(pdftotext)
        if tool_dir:
            existing = env.get("PATH", SYSTEM.get("PATH", ""))
            env["PATH"] = f"{tool_dir};{existing}" if existing else tool_dir
    return SYSTEM | env


class Popen(subprocess.Popen):
    def __init__(self, args, *rest, **options):
        if options.get("env") is not None:
            options["env"] = environment(options["env"])
        if options.get("text") or options.get("universal_newlines"):
            options.setdefault("encoding", "utf-8")
        if not isinstance(args, str):
            args = [str(word) for word in args]
        super().__init__(args, *rest, **options)

    def send_signal(self, number):
        # A console event would reach the test too.
        if number == signal.SIGINT:
            missing("way to send Ctrl-C to one process")()
        self.kill()


subprocess.Popen = Popen


def waiting(pipe):
    """The number of bytes in a pipe. A closed pipe counts as ready."""
    count = ctypes.c_ulong()
    handle = msvcrt.get_osfhandle(pipe if isinstance(pipe, int) else pipe.fileno())
    peek = ctypes.windll.kernel32.PeekNamedPipe
    if not peek(ctypes.c_void_p(handle), None, 0, None, ctypes.byref(count), None):
        return 1
    return count.value


def select_pipes(readers, writers, errors, limit=None):
    """select.select for sockets, or for one or more pipes to read."""
    pipes = any(isinstance(reader, io.IOBase) for reader in readers)
    if writers or errors or not pipes:
        return select_sockets(readers, writers, errors, limit)
    end = None if limit is None else time.monotonic() + limit
    while True:
        ready = [reader for reader in readers if waiting(reader)]
        if ready or (end is not None and time.monotonic() >= end):
            return ready, [], []
        time.sleep(0.002)


class PipeSelector:
    def __init__(self):
        self.readers = []

    def __enter__(self):
        return self

    def __exit__(self, *_):
        pass

    def register(self, reader, _):
        self.readers.append(reader)

    def select(self, limit):
        return select_pipes(self.readers, [], [], limit)[0]


select_sockets = select.select
select.select = select_pipes
# reference_contract.py waits for the server's pipe.
sys.path.insert(0, str(ROOT / "scripts/dev"))
contract = importlib.import_module("reference_contract")
contract.selectors = types.SimpleNamespace(DefaultSelector=PipeSelector, EVENT_READ=1)
write_text = pathlib.Path.write_text


def write(self, text, *rest, **options):
    if text.startswith("#!/bin/sh"):
        missing("shell scripts")()
    options.setdefault("encoding", "utf-8")
    options.setdefault("newline", "\n")
    return write_text(self, text, *rest, **options)


pathlib.Path.write_text = write
symlink_to = pathlib.Path.symlink_to


def link(self, *rest, **options):
    try:
        symlink_to(self, *rest, **options)
    except OSError:
        missing("right to make links in this account")()
    if not self.is_symlink():
        missing("links in Wine")()


pathlib.Path.symlink_to = link
# Permissions are access lists here.
pathlib.Path.chmod = missing("permission bits")

signal.SIGKILL = signal.SIGTERM

suite = pathlib.Path(sys.argv[1]).resolve()
sys.argv = sys.argv[1:]
sys.path.insert(0, str(suite.parent))
runpy.run_path(str(suite), run_name="__main__")
