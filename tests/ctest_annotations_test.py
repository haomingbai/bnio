"""Check the public annotations emitted for a failed CTest run."""

from pathlib import Path
import subprocess
import sys


report = """<testsuite>
  <testcase name="bnio.basic.pass" />
  <testcase name="bnio.basic.skip"><skipped /></testcase>
  <testcase name="bnio.basic.failure">
    <failure message="Failed"/>
    <system-out>/Users/runner/work/bnio/bnio/tests/basic/example_test.cpp:42: Failure
::warning::arbitrary output
  Actual: false
Expected: true
    </system-out>
  </testcase>
  <testcase name="bnio.integration.timeout"><failure message="Timeout"/></testcase>
  <testcase name="bnio.bad%0A::warning::text"><failure/></testcase>
</testsuite>"""
script = Path(__file__).resolve().parents[1] / "scripts/ctest_annotations.py"
output = subprocess.run(
    [sys.executable, script], input=report, text=True, capture_output=True
)
assert output.returncode == 0, output.stderr
assert output.stdout.splitlines() == [
    "::error file=tests/basic/example_test.cpp,line=42::bnio.basic.failure",
    "::error::bnio.integration.timeout",
], output.stdout
