#!/usr/bin/env python3
"""Derive one GitHub issue per PR section of a plan file.

    python3 docs/plan/plan_to_issues.py docs/plan/m1.md > docs/plan/m1-issues.json

A section starts with "### <id>: <title>", where <id> is P<nn> or O<n>. The output
is a JSON array of {id, title, body, labels, depends_on}. depends_on holds the hard
dependencies only: ids on the "Depends on" line before any "(" or "Soft:".
"""
import json
import re
import sys

REPO_BLOB = "https://github.com/nate-raubenheimer/sonic-portal/blob/main/docs/plan/m1.md"
HEAD = re.compile(r"^### ((?:P\d{2}|O\d)): (.+)$")
ID = re.compile(r"\b(?:P\d{2}|O\d|C\d)\b")


def anchor(heading):
	slug = re.sub(r"[^a-z0-9 _-]", "", heading.lower())
	return slug.replace(" ", "-")


def sections(lines):
	cur = None
	for line in lines:
		m = HEAD.match(line)
		if m:
			if cur:
				yield cur
			cur = {"id": m.group(1), "title": m.group(2), "heading": line[4:], "lines": []}
		elif line.startswith("## ") and cur:
			yield cur
			cur = None
		elif cur:
			cur["lines"].append(line)
	if cur:
		yield cur


def parse(sec):
	lines = sec["lines"]
	labels_line = next(l for l in lines if l.startswith("Labels: "))
	labels_part, _, gate = labels_line[len("Labels: "):].partition(". Review gate: ")
	labels = [l.strip() for l in labels_part.split(",")]
	after_labels = lines[lines.index(labels_line) + 1:]
	summary = next(l for l in after_labels if l.strip() and not l.startswith("-"))
	dep_line = next(l for l in lines if "**Depends on:**" in l)
	dep_text = dep_line.split("**Depends on:**", 1)[1]
	dep_text = re.split(r"\(|Soft:", dep_text, maxsplit=1)[0]
	depends = ID.findall(dep_text)
	start = next(i for i, l in enumerate(lines) if l.strip() == "- Verification")
	verification = [l for l in lines[start + 1:] if l.strip()]
	body = "\n".join([
		summary,
		"",
		f"Plan section: {REPO_BLOB}#{anchor(sec['heading'])}",
		f"Review gate: {gate.rstrip('.')}.",
		"",
		"## Verification",
		"",
		*[l[2:] if l.startswith("  ") else l for l in verification],
	])
	return {"id": sec["id"], "title": sec["heading"], "body": body, "labels": labels, "depends_on": depends}


def main(path):
	with open(path, encoding="utf-8") as f:
		lines = f.read().splitlines()
	issues = [parse(s) for s in sections(lines)]
	ids = {i["id"] for i in issues}
	for i in issues:
		missing = [d for d in i["depends_on"] if d not in ids]
		if missing:
			sys.exit(f"{i['id']} depends on unknown ids {missing}")
	json.dump(issues, sys.stdout, indent=2, ensure_ascii=False)
	sys.stdout.write("\n")


if __name__ == "__main__":
	main(sys.argv[1])
