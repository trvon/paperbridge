"""Completion scripts, run in the real shells against the real command tree."""

import os
import pty
import re
import select
import shutil
import subprocess
import sys
import tempfile
import time
import unittest
from pathlib import Path

BINARY = Path(__file__).resolve().parents[2] / "target/cpp-debug/paperbridge-cpp"
if __name__ == "__main__" and len(sys.argv) > 1 and not sys.argv[1].startswith("-"):
    BINARY = Path(sys.argv.pop(1)).resolve()

# A line to complete, what must be offered, and what must not.
CASES = (
    ("paperbridge pap", ["papers"], ["library"]),
    ("paperbridge papers se", ["search"], ["serve"]),
    ("paperbridge --json papers cit", ["cited-by"], []),
    ("paperbridge papers search --ca", ["--cache"], ["--limit"]),
    ("paperbridge papers search --js", ["--json"], []),
    ("paperbridge papers search --cache o", ["only", "off"], ["include"]),
    ("paperbridge config set allow_w", ["allow_writes"], ["allow_zotero"]),
    ("paperbridge config snippet o", ["opencode"], ["claude"]),
    ("paperbridge completions z", ["zsh"], ["bash"]),
    ("paperbridge papers add no", ["notes.md"], ["--title"]),
    ("paperbridge papers add x --metadata no", ["notes.md"], ["--title"]),
    ("paperbridge item update --ti", ["--title"], ["--file"]),
)

# Ctrl-X completes and writes the offered words to a file.
RECORD = r"""
compadd() {
  local -a got
  if [[ " ${@[1,(i)-(|-)]} " != *" -"[a-zA-Z0-9]#[OAD]" "* ]]; then
    builtin compadd -O got "$@"
    print -rl -- $got >> offered.new
  fi
  builtin compadd "$@"
}
record() {
  : > offered.new
  _main_complete
  print -l '' . >> offered.new
  command mv -f offered.new offered
  zle -R
}
setopt extended_glob
KEYTIMEOUT=1  # Ctrl-X also starts longer keys.
zle -C record complete-word record
bindkey '^X' record
bindkey '^U' kill-whole-line
print -l '' . > offered
"""


def shell(program, script, *args, cwd=None):
    return subprocess.run(
        [program, *args],
        input=script,
        capture_output=True,
        text=True,
        timeout=60,
        cwd=cwd,
        check=False,
    )


def script(name):
    # No home and no config: this runs whenever a shell starts.
    result = subprocess.run(
        [BINARY, "completions", name],
        env={"PAPERBRIDGE_CONFIG": "/nonexistent"},
        capture_output=True,
        text=True,
        timeout=10,
        check=True,
    )
    return result.stdout


class Completions(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.home = Path(temp.name)
        (self.home / "notes.md").touch()

    def check(self, line, offered, wanted, unwanted):
        with self.subTest(line=line):
            for word in wanted:
                self.assertIn(word, offered)
            for word in unwanted:
                self.assertNotIn(word, offered)

    def test_every_command_and_option_is_there(self):
        scripts = {name: script(name) for name in ("bash", "fish", "zsh")}

        def visit(path):
            usage = subprocess.run(
                [BINARY, *path, "--help"], capture_output=True, text=True, check=True
            ).stdout
            for option in set(
                re.findall(r"^ +(?:-\w, *)?--([a-z-]+)", usage, re.MULTILINE)
            ):
                self.assertIn(f"--{option}", scripts["bash"])
                self.assertIn(f"--{option}", scripts["zsh"])
                self.assertIn(f"-l {option}", scripts["fish"])
            if path:
                self.assertIn(f'"{" ".join(path)}")', scripts["bash"])
            names = usage.partition("SUBCOMMANDS:")[2]
            found = re.findall(r"^  ([a-z][a-z-]*)", names, re.MULTILINE)
            return 1 + sum(visit([*path, name]) for name in found)

        self.assertGreater(visit([]), 40)

    def test_unknown_shell(self):
        result = subprocess.run(
            [BINARY, "completions", "tcsh"], capture_output=True, text=True, check=False
        )
        self.assertEqual((result.returncode, result.stdout), (2, ""))

    @unittest.skipUnless(shutil.which("bash"), "no bash")
    def test_bash(self):
        source = script("bash")
        (self.home / "c.bash").write_text(source)
        for line, wanted, unwanted in CASES:
            words = " ".join(f"'{word}'" for word in line.split(" "))
            result = shell(
                shutil.which("bash"),
                f"source ./c.bash; COMP_WORDS=({words}); "
                f"COMP_CWORD={len(line.split(' ')) - 1}; _paperbridge; "
                # The shell offers files if there is nothing else.
                f"[ ${{#COMPREPLY[@]}} = 0 ] && COMPREPLY=($(compgen -f -- "
                f'"${{COMP_WORDS[COMP_CWORD]}}")); printf "%s\\n" "${{COMPREPLY[@]}}"',
                "--norc",
                cwd=self.home,
            )
            self.assertEqual(result.stderr, "", line)
            self.check(line, result.stdout.split(), wanted, unwanted)

    def zsh(self, *start):
        """Yields what an interactive zsh offers for each case."""
        out = self.home / "offered"
        (self.home / "rc").write_text("\n".join([*start, RECORD]))
        parent, child = pty.openpty()
        self.addCleanup(os.close, parent)
        with subprocess.Popen(
            [shutil.which("zsh"), "-f", "-i"],
            cwd=self.home,
            env={"HOME": str(self.home), "PATH": os.environ["PATH"], "TERM": "dumb"},
            stdin=child,
            stdout=child,
            stderr=child,
        ) as process:
            os.close(child)
            os.write(parent, b". ./rc\n")
            try:
                for case in [None, *CASES]:
                    if case:
                        os.write(parent, case[0].encode() + b"\x18")
                    deadline = time.monotonic() + 20
                    while not (out.exists() and out.read_text().endswith("\n.\n")):
                        if select.select([parent], [], [], 0.02)[0]:
                            os.read(parent, 65536)
                        self.assertLess(time.monotonic(), deadline, case)
                    words = [word.rstrip("= ") for word in out.read_text().split("\n")]
                    out.unlink()
                    os.write(parent, b"\x15")
                    if case:
                        yield *case, words
            finally:
                process.kill()

    @unittest.skipUnless(shutil.which("zsh"), "no zsh")
    def test_zsh(self):
        # A file in fpath and a sourced script must behave the same.
        (self.home / "_paperbridge").write_text(script("zsh"))
        for start in (
            ("fpath=($PWD $fpath)", "autoload -Uz compinit", "compinit -u -D"),
            ("autoload -Uz compinit", "compinit -u -D", ". ./_paperbridge"),
        ):
            for line, wanted, unwanted, offered in self.zsh(*start):
                self.check(line, offered, wanted, unwanted)

    @unittest.skipUnless(shutil.which("fish"), "no fish")
    def test_fish(self):
        (self.home / "c.fish").write_text(script("fish"))
        for line, wanted, unwanted in CASES:
            result = shell(
                shutil.which("fish"),
                f"source c.fish; complete -C '{line}'",
                "--no-config",
                cwd=self.home,
            )
            offered = [row.split("\t")[0] for row in result.stdout.splitlines()]
            self.check(line, offered, wanted, unwanted)


if __name__ == "__main__":
    unittest.main()
