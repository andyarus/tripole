"""Check Jenkins' completed builds and archived artifacts, never the live workspace."""
import hashlib
import json
import shutil
import sys
from pathlib import Path
from xml.etree import ElementTree as ET


def require(condition, message):
    if not condition:
        raise SystemExit(f"T13: {message}")


def main():
    tmp, out = map(Path, sys.argv[1:3])
    rows = (tmp / "builds.tsv").read_text().splitlines()
    require(len(rows) == 5 and rows[0].startswith("Jenkins\t"), rows)
    summary = {
        "sha": sys.argv[3],
        "jenkins": rows[0].split("\t")[1],
        "war_sha256": hashlib.sha256((tmp / "jenkins.war").read_bytes()).hexdigest(),
        "job": "T13",
        "type": "Freestyle / core ArtifactArchiver",
        "pipeline_executed": False,
        "builds": [],
    }
    plan = [("baseline", "SUCCESS"), ("G01_2341", "FAILURE"),
            ("no_tests", "FAILURE"), ("restored", "SUCCESS")]
    for number, (case, expected) in enumerate(plan, 1):
        require(rows[number] == f"{number}\t{expected}", rows[number])
        run = tmp / "home/jobs/T13/builds" / str(number)
        require(ET.parse(run / "build.xml").findtext("result") == expected,
                f"{case} disagrees with persisted build result")
        archive = run / "archive/evidence"
        folder = out / f"{number}-{case}"
        folder.mkdir(exist_ok=True)
        for name in ("check.log", "exit-code", "junit.xml"):
            target = folder / name
            target.unlink(missing_ok=True)
            if (archive / name).is_file():
                shutil.copyfile(archive / name, target)
        log = (folder / "check.log").read_text()
        rc = int((folder / "exit-code").read_text())
        require((rc == 0) == (expected == "SUCCESS"), f"{case} exit {rc}")
        xml = folder / "junit.xml"
        cases = ET.parse(xml).findall(".//testcase") if xml.is_file() else []
        failed = sorted(c.get("name") for c in cases if c.find("failure") is not None)
        if number == 3:
            require(not cases and "No tests were found" in log, "unexpected no-tests result")
        else:
            expected_tests = {"wire", "codec", "model", "examples", "vectors", "opening_vectors",
                              "replay", "opening", "archive", "network", "serial"}
            require(len(cases) == len(expected_tests)
                    and {c.get("name") for c in cases} == expected_tests
                    and all(c.find("skipped") is None for c in cases),
                    f"{case} did not run all {len(expected_tests)} tests")
            # The opening suite also checks backward compatibility with G01.
            require(failed == (["examples", "network", "opening", "replay"] if number == 2 else []),
                    f"{case} failures {failed}")
        summary["builds"].append(dict(number=number, case=case, result=expected,
                                      exit_code=rc, tests=len(cases), failed=failed,
                                      artifacts=sorted(p.name for p in folder.iterdir())))
    summary["status"] = "passed"
    text = json.dumps(summary, indent=2) + "\n"
    (out / "summary.json").write_text(text)
    print(text)


if __name__ == "__main__":
    main()
