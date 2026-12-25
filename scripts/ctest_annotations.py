"""Read CTest JUnit XML and annotate failed cases in GitHub Actions."""

import re
import sys
import xml.etree.ElementTree as ET


# Only publish a test identifier and the first GoogleTest source location.
location = re.compile(
    r"(?:^|/)(tests/(?:\w+/)*\w+\.(?:cpp|h)):(\d+): Failure$",
    re.ASCII | re.MULTILINE,
)
for case in ET.parse(sys.stdin.buffer).findall("testcase[failure]"):
    name = case.get("name", "")
    if not re.fullmatch(r"bnio\.[\w./-]{1,240}", name, re.ASCII):
        continue
    match = location.search(case.findtext("system-out", ""))
    where = f" file={match[1]},line={match[2]}" if match else ""
    print(f"::error{where}::{name}")
