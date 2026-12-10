"""Reject mutable external actions and reusable workflows in GitHub CI."""
from pathlib import Path
import re
import sys

import yaml


def references(workflow):
    def fields(node):
        return {str(key).lower(): value for key, value in node.items()}

    for job in fields(workflow)["jobs"].values():
        for node in [job, *fields(job).get("steps", [])]:
            if "uses" in fields(node):
                yield fields(node)["uses"]


def main(root):
    errors = 0
    for path in sorted([*root.glob("*.yaml"), *root.glob("*.yml")]):
        for ref in references(yaml.safe_load(path.read_text())):
            if isinstance(ref, str) and (ref.startswith("./") or
                    re.fullmatch(r"[\w.-]+/[\w./-]+@[0-9a-fA-F]{40}", ref)):
                continue
            print(f"{path.name}: external uses must have a full commit SHA: {ref}", file=sys.stderr)
            errors += 1
    return bool(errors)


if __name__ == "__main__":
    sys.exit(main(Path(__file__).resolve().parents[1] / ".github/workflows"))
