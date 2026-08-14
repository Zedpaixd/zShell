import os
import pathlib
import subprocess
import sys
import tempfile
import unittest

ROOT = pathlib.Path(__file__).resolve().parent
BINARY = pathlib.Path(os.environ.get("BUDGET_SHELL", ROOT / "budget_shell"))


def run_shell(command, *, cwd=None, env=None, timeout=5):
    merged_env = os.environ.copy()
    if env is not None:
        merged_env.update(env)
    return subprocess.run(
        [str(BINARY), "-c", command],
        cwd=cwd,
        env=merged_env,
        text=True,
        capture_output=True,
        timeout=timeout,
        check=False,
    )


class BudgetShellTests(unittest.TestCase):
    def test_simple_command(self):
        result = run_shell("printf 'hello\\n'")
        self.assertEqual(result.returncode, 0)
        self.assertEqual(result.stdout, "hello\n")

    def test_double_quoted_argument(self):
        result = run_shell('printf "%s\\n" "hello world"')
        self.assertEqual(result.returncode, 0)
        self.assertEqual(result.stdout, "hello world\n")

    def test_single_quoted_argument(self):
        result = run_shell("printf '%s\\n' 'hello world'")
        self.assertEqual(result.returncode, 0)
        self.assertEqual(result.stdout, "hello world\n")

    def test_backslash_escaped_space(self):
        result = run_shell(r"printf '%s\n' hello\ world")
        self.assertEqual(result.returncode, 0)
        self.assertEqual(result.stdout, "hello world\n")

    def test_quoted_pipe_is_literal(self):
        result = run_shell("printf '%s\\n' 'left|right'")
        self.assertEqual(result.returncode, 0)
        self.assertEqual(result.stdout, "left|right\n")

    def test_empty_quoted_argument(self):
        result = run_shell("printf '<%s>\\n' ''")
        self.assertEqual(result.returncode, 0)
        self.assertEqual(result.stdout, "<>\n")

    def test_pipeline(self):
        result = run_shell("printf 'a\\nb\\nc\\n' | grep b | tr b B")
        self.assertEqual(result.returncode, 0)
        self.assertEqual(result.stdout, "B\n")

    def test_large_pipeline_does_not_deadlock(self):
        result = run_shell("python3 -c 'import sys;sys.stdout.write(\"x\"*200000)' | wc -c", timeout=10)
        self.assertEqual(result.returncode, 0)
        self.assertEqual(int(result.stdout.strip()), 200000)

    def test_output_redirection_truncate(self):
        with tempfile.TemporaryDirectory() as directory:
            path = pathlib.Path(directory) / "out.txt"
            result = run_shell("printf 'first\\n' > out.txt", cwd=directory)
            self.assertEqual(result.returncode, 0)
            self.assertEqual(path.read_text(), "first\n")
            result = run_shell("printf 'second\\n' > out.txt", cwd=directory)
            self.assertEqual(result.returncode, 0)
            self.assertEqual(path.read_text(), "second\n")

    def test_output_redirection_append(self):
        with tempfile.TemporaryDirectory() as directory:
            path = pathlib.Path(directory) / "out.txt"
            self.assertEqual(run_shell("printf 'one\\n' > out.txt", cwd=directory).returncode, 0)
            self.assertEqual(run_shell("printf 'two\\n' >> out.txt", cwd=directory).returncode, 0)
            self.assertEqual(path.read_text(), "one\ntwo\n")

    def test_input_redirection(self):
        with tempfile.TemporaryDirectory() as directory:
            path = pathlib.Path(directory) / "in.txt"
            path.write_text("alpha\nbeta\n")
            result = run_shell("wc -l < in.txt", cwd=directory)
            self.assertEqual(result.returncode, 0)
            self.assertEqual(int(result.stdout.strip()), 2)

    def test_redirection_and_pipeline(self):
        with tempfile.TemporaryDirectory() as directory:
            source = pathlib.Path(directory) / "in.txt"
            destination = pathlib.Path(directory) / "out.txt"
            source.write_text("alpha\nbeta\ngamma\n")
            result = run_shell("cat < in.txt | grep a > out.txt", cwd=directory)
            self.assertEqual(result.returncode, 0)
            self.assertEqual(destination.read_text(), "alpha\nbeta\ngamma\n")

    def test_builtin_dirname(self):
        result = run_shell("dirname /usr/local/bin file.txt /")
        self.assertEqual(result.returncode, 0)
        self.assertEqual(result.stdout, "/usr/local\n.\n/\n")

    def test_builtin_dirname_redirect(self):
        with tempfile.TemporaryDirectory() as directory:
            path = pathlib.Path(directory) / "dirname.txt"
            result = run_shell("dirname /usr/local/bin > dirname.txt", cwd=directory)
            self.assertEqual(result.returncode, 0)
            self.assertEqual(path.read_text(), "/usr/local\n")

    def test_help(self):
        result = run_shell("help")
        self.assertEqual(result.returncode, 0)
        self.assertIn("Built-ins: dirname, history, help, exit.", result.stdout)

    @unittest.skipUnless(sys.platform.startswith("linux"), "Linux-specific bundled executable lookup")
    def test_bundled_cp_is_preferred_safely(self):
        with tempfile.TemporaryDirectory() as directory:
            root = pathlib.Path(directory)
            shell = root / "budget_shell"
            shell.write_bytes(BINARY.read_bytes())
            shell.chmod(0o755)
            bundled = root / "bin"
            bundled.mkdir()
            cp = bundled / "cp"
            cp.write_text("#!/bin/sh\nprintf 'bundled-cp\n'\n")
            cp.chmod(0o755)
            result = subprocess.run(
                [str(shell), "-c", "cp source destination"],
                text=True,
                capture_output=True,
                timeout=5,
                check=False,
            )
            self.assertEqual(result.returncode, 0)
            self.assertEqual(result.stdout, "bundled-cp\n")

    def test_cp_and_mv_via_path(self):
        with tempfile.TemporaryDirectory() as directory:
            source = pathlib.Path(directory) / "source.txt"
            copied = pathlib.Path(directory) / "copied.txt"
            moved = pathlib.Path(directory) / "moved.txt"
            source.write_text("payload")
            self.assertEqual(run_shell("cp source.txt copied.txt", cwd=directory).returncode, 0)
            self.assertEqual(copied.read_text(), "payload")
            self.assertEqual(run_shell("mv copied.txt moved.txt", cwd=directory).returncode, 0)
            self.assertFalse(copied.exists())
            self.assertEqual(moved.read_text(), "payload")

    def test_tilde_expansion(self):
        with tempfile.TemporaryDirectory() as home:
            result = run_shell("printf '%s\\n' ~/project", env={"HOME": home})
            self.assertEqual(result.returncode, 0)
            self.assertEqual(result.stdout, f"{home}/project\n")

    def test_nonexistent_command_returns_127(self):
        result = run_shell("definitely-not-a-real-command-7f4b09")
        self.assertEqual(result.returncode, 127)
        self.assertIn("definitely-not-a-real-command-7f4b09", result.stderr)

    def test_unmatched_quote_is_rejected(self):
        result = run_shell("printf 'broken")
        self.assertEqual(result.returncode, 2)
        self.assertIn("unmatched quote", result.stderr)

    def test_trailing_escape_is_rejected(self):
        result = run_shell("printf broken\\")
        self.assertEqual(result.returncode, 2)
        self.assertIn("trailing escape", result.stderr)

    def test_missing_redirect_target_is_rejected(self):
        result = run_shell("printf hello >")
        self.assertEqual(result.returncode, 2)
        self.assertIn("redirection requires a file name", result.stderr)

    def test_empty_pipeline_command_is_rejected(self):
        result = run_shell("printf hello || wc -c")
        self.assertEqual(result.returncode, 2)
        self.assertIn("empty pipeline command", result.stderr)

    def test_multiple_output_redirects_are_rejected(self):
        result = run_shell("printf hello > a > b")
        self.assertEqual(result.returncode, 2)
        self.assertIn("multiple output redirects", result.stderr)

    def test_semicolon_is_not_command_syntax(self):
        result = run_shell("printf '%s\\n' 'safe;echo not-executed'")
        self.assertEqual(result.returncode, 0)
        self.assertEqual(result.stdout, "safe;echo not-executed\n")

    def test_command_substitution_is_not_expanded(self):
        result = run_shell("printf '%s\\n' '$(id)'")
        self.assertEqual(result.returncode, 0)
        self.assertEqual(result.stdout, "$(id)\n")

    def test_long_argument(self):
        payload = "A" * 50000
        result = run_shell(f"printf '%s' '{payload}'", timeout=10)
        self.assertEqual(result.returncode, 0)
        self.assertEqual(result.stdout, payload)

    def test_pipeline_returns_last_command_status(self):
        result = run_shell("printf 'x\\n' | grep y")
        self.assertEqual(result.returncode, 1)

    def test_interactive_history(self):
        result = subprocess.run(
            [str(BINARY)],
            input="printf 'first\\n'\nhistory\nexit\n",
            text=True,
            capture_output=True,
            timeout=5,
            check=False,
        )
        self.assertEqual(result.returncode, 0)
        self.assertIn("1 -> printf 'first\\n'", result.stdout)
        self.assertIn("0 -> history", result.stdout)


if __name__ == "__main__":
    unittest.main(verbosity=2)
