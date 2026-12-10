"""Seeded path mutations for the Python adapter at the worker filesystem boundary."""
import random
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "ci"))
from ios_stage import entry_parts


def main():
    rng = random.Random(7)
    pieces = ["", ".", "..", ".git", "a", "a b", "icon.png", "\x00", "x:y", "\\", "é", "/", "a" * 256]
    for _ in range(4096):
        candidate = "/".join(rng.choices(pieces, k=rng.randrange(1, 10)))
        try:
            parts = entry_parts(candidate)
        except ValueError:
            continue
        assert candidate == "/".join(parts) and len(candidate.encode()) <= 1024
        assert all(p and not p.startswith(".") and not set(p) & {":", "\\", "\0"} for p in parts)
        assert Path(*parts).as_posix() == candidate and not Path(candidate).is_absolute()
    print("4096 seeded iOS asset-path cases passed")


if __name__ == "__main__":
    main()
