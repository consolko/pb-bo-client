"""Run independent FB2 and EPUB measurements with a host audit_check binary."""

import argparse
import json
import os
from pathlib import Path
import subprocess
import tempfile

from audit_fixtures import archive


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("audit_check", type=Path)
    parser.add_argument("--runs", type=int, default=3)
    args = parser.parse_args()
    if args.runs < 1:
        parser.error("--runs must be positive")
    environment = dict(os.environ, QT_QPA_PLATFORM="offscreen", QT_QUICK_BACKEND="software")
    with tempfile.TemporaryDirectory(prefix="bookorbit-progress-") as directory:
        root = Path(directory)
        cases = []
        # Supported prose near the input and XML node limits, plus a long
        # section where all four kinds of lookup reuse one immutable index.
        for name, count, length in [
            ("short", 300, 1000),
            ("dense", 60000, 32),
            ("large", 8000, 2000),
            ("lookup", 10000, 80),
        ]:
            path = root / (name + ".fb2")
            paragraph = b"<p>" + b"x" * length + b"</p>"
            path.write_bytes(
                b'<FictionBook xmlns="http://www.gribuser.ru/xml/fictionbook/2.0"><body><section>'
                + paragraph * count + b"</section></body></FictionBook>"
            )
            cases.append(("fb2", path, count if name == "lookup" else 0))
        chapter = root / "chapter.epub"
        chapter.write_bytes(archive(
            "<h2>Chapter</h2><p>abc🚀  <![CDATA[first   line  ]]><span>next</span></p>"
            + ("<p>" + "x" * 1024 + "</p>") * 3072
        ))
        cases.extend([("epub-point", chapter, 0), ("epub-context", chapter, 0)])
        for run in range(1, args.runs + 1):
            for operation, path, paragraphs in cases:
                output = subprocess.check_output(
                    [args.audit_check.resolve(), "--measure-progress", operation, path, str(paragraphs)],
                    env=environment,
                )
                report = json.loads(output)
                report["run"] = run
                print(json.dumps(report, sort_keys=True), flush=True)


if __name__ == "__main__":
    main()
