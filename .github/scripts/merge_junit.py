#!/usr/bin/env python3
"""Merge per-group ctest junit files into one junit file.

Usage: merge_junit.py <output.xml> <input1.xml> [input2.xml ...]

All <testsuite> elements from the inputs are collected under a single
<testsuites> root. The merge fails (nonzero exit) on unreadable or
unparseable inputs and when the merged result contains no testcases, so
the downstream count gate can never pass on an empty merge.
"""

import copy
import sys
import xml.etree.ElementTree as ET


def local_name(tag):
    return tag.rsplit("}", 1)[-1] if "}" in tag else tag


def collect_suites(path):
    try:
        tree = ET.parse(path)
    except (OSError, ET.ParseError) as exc:
        print(f"merge_junit: cannot parse {path}: {exc}", file=sys.stderr)
        raise SystemExit(1)
    root = tree.getroot()
    name = local_name(root.tag)
    if name == "testsuite":
        return [copy.deepcopy(root)]
    if name == "testsuites":
        suites = [copy.deepcopy(child) for child in root if local_name(child.tag) == "testsuite"]
        if suites:
            return suites
        cases = [copy.deepcopy(child) for child in root if local_name(child.tag) == "testcase"]
        if cases:
            suite = ET.Element("testsuite", {"name": path})
            for case in cases:
                suite.append(case)
            return [suite]
    print(f"merge_junit: {path}: unexpected root element <{name}>", file=sys.stderr)
    raise SystemExit(1)


def main(argv):
    if len(argv) < 3:
        print("usage: merge_junit.py <output.xml> <input1.xml> [input2.xml ...]", file=sys.stderr)
        return 2
    output = argv[1]
    inputs = argv[2:]
    merged = ET.Element("testsuites")
    total = failures = errors = skipped = 0
    for path in inputs:
        for suite in collect_suites(path):
            for case in suite.iter():
                if local_name(case.tag) != "testcase":
                    continue
                total += 1
                child_names = {local_name(child.tag) for child in case}
                if "failure" in child_names:
                    failures += 1
                if "error" in child_names:
                    errors += 1
                if "skipped" in child_names:
                    skipped += 1
            merged.append(suite)
    if total == 0:
        print("merge_junit: merged result contains zero testcases", file=sys.stderr)
        return 1
    merged.set("tests", str(total))
    merged.set("failures", str(failures))
    merged.set("errors", str(errors))
    merged.set("skipped", str(skipped))
    tree = ET.ElementTree(merged)
    ET.indent(tree, space="  ")
    tree.write(output, encoding="utf-8", xml_declaration=True)
    print(f"merged {len(inputs)} junit files: {total} testcases -> {output}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main(sys.argv))
