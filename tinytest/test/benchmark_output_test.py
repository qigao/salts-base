import errno
import os
import re
import subprocess
import sys
import unittest
from concurrent.futures import ThreadPoolExecutor
from contextlib import ExitStack


def read_terminal(master):
    chunks = []
    while True:
        try:
            chunk = os.read(master, 4096)
        except OSError as error:
            if error.errno != errno.EIO:
                raise
            break
        if not chunk:
            break
        chunks.append(chunk)
    return b"".join(chunks).decode("utf-8")


class BenchmarkOutputTest(unittest.TestCase):
    def run_benchmark(self, *args, stdout=subprocess.PIPE, no_color="1", term="xterm"):
        env = {**os.environ, "NO_COLOR": no_color, "TT_USE_TAP": "0", "TERM": term}
        return subprocess.run(
            [BENCHMARK, *args], stdout=stdout, stderr=subprocess.PIPE,
            env=env, check=True, timeout=15, text=True, encoding="utf-8",
        ).stdout

    def test_redirected_output_shows_tables_and_allows_explicit_color(self):
        plain = self.run_benchmark(term="dumb")
        self.assertIn("Benchmark: operations", plain)
        self.assertIn("Benchmark: io", plain)
        self.assertRegex(plain, r"│ bytes/sample +│ +16 │")
        self.assertRegex(plain, r"(?m)^ +╭─+┬")
        self.assertNotIn("| :---", plain)
        self.assertNotIn("\x1b", plain)
        colored = self.run_benchmark("--color")
        self.assertIn("\x1b[35mBenchmark: io\x1b[0m", colored)
        self.assertIn("\x1b[36mMetric", colored)
        self.assertNotIn("\x1b", self.run_benchmark("--color", "--no-color"))

    def test_tap_keeps_benchmark_metrics_in_plain_comments(self):
        output = self.run_benchmark("--tap", "--color")
        self.assertTrue(output.startswith("TAP version 13\n1..1\n"))
        self.assertIn("# benchmark io  samples=2  ops/sample=4  bytes/sample=16", output)
        self.assertNotIn("|", output)
        self.assertNotIn("│", output)
        self.assertNotIn("\x1b", output)

    def run_terminal_benchmark(self, columns):
        import fcntl
        import pty
        import struct
        import termios

        reader = ThreadPoolExecutor(max_workers=1)
        with ExitStack() as resources:
            master, slave = pty.openpty()
            resources.callback(os.close, master)
            resources.enter_context(reader)
            # Close the slave before joining the reader so it sees EOF.
            resources.callback(os.close, slave)
            fcntl.ioctl(slave, termios.TIOCSWINSZ, struct.pack("HHHH", 40, columns, 0, 0))
            output = reader.submit(read_terminal, master)
            self.run_benchmark("--no-color", stdout=slave, no_color="")
        return output.result()

    @unittest.skipUnless(os.name == "posix", "requires the POSIX PTY API")
    def test_terminal_table_fits_available_columns(self):
        for columns, pairs in ((24, 0), (48, 1), (80, 2), (200, 3)):
            with self.subTest(columns=columns):
                output = self.run_terminal_benchmark(columns)
                self.assertNotIn("\x1b", output)
                if pairs == 0:
                    self.assertIn("ops/sample=4", output)
                    self.assertIn("bytes/sample=16", output)
                    self.assertNotIn("│", output)
                    lines = re.findall(r"^ {4,}[^\r\n]+", output, re.MULTILINE)
                else:
                    self.assertIn("Benchmark: io", output)
                    self.assertRegex(output, r"their\s+columns")
                    self.assertRegex(output, r"│ bytes/sample +│ +16 │")
                    lines = [
                        line for line in output.splitlines()
                        if line.lstrip().startswith(("╭", "│", "├", "╰"))
                    ]
                    self.assertEqual({line.count("┬") for line in lines if "╭" in line},
                                     {pairs * 2 - 1})
                self.assertTrue(lines)
                self.assertTrue(all(len(line) <= columns for line in lines))


if __name__ == "__main__":
    BENCHMARK = sys.argv.pop()
    unittest.main()
