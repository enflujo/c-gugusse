"""Asigna y registra una versión de Gugusse EnFlujo en GitHub Actions."""

import os
import re
import subprocess
from datetime import datetime, timezone
from email.utils import format_datetime
from pathlib import Path


TAG_PREFIX = "enflujo-v"
EPOCH = "1:"
CHANGELOG = Path("debian/changelog")
BOT = "github-actions[bot] <41898282+github-actions[bot]@users.noreply.github.com>"
VERSION = r"(0|[1-9][0-9]*)\.(0|[1-9][0-9]*)\.(0|[1-9][0-9]*)"


def git(*args):
    return subprocess.check_output(["git", *args], text=True, encoding="utf-8").strip()


def version_tuple(value):
    if not re.fullmatch(VERSION, value):
        raise ValueError(f"Versión no válida: {value}")
    return tuple(map(int, value.split(".")))


def increment(message, choice):
    if choice in ("patch", "minor", "major"):
        return choice
    if choice != "auto":
        raise ValueError(f"Incremento no válido: {choice}")
    markers = set(re.findall(r"\[(patch|minor|major|skip release)\]", message.lower()))
    if len(markers) > 1:
        raise ValueError("Usa una sola indicación de versión en el último commit.")
    marker = next(iter(markers), "patch")
    return None if marker == "skip release" else marker


def next_version(current, choice):
    major, minor, patch = version_tuple(current)
    updated = {
        "patch": (major, minor, patch + 1),
        "minor": (major, minor + 1, 0),
        "major": (major + 1, 0, 0),
    }
    return ".".join(map(str, updated[choice]))


def changelog_version(text):
    header = re.match(r"c-gugusse \(" + EPOCH + "(" + VERSION + r")\) ", text)
    if not header:
        raise ValueError("Falta la versión de EnFlujo en debian/changelog.")
    return header[1]


def release_data(version, revision):
    return {"publish": "true", "version": version, "tag": TAG_PREFIX + version, "revision": revision}


def prepare(run_id, choice):
    if not run_id.isascii() or not run_id.isdecimal():
        raise ValueError("Identificador de ejecución no válido.")
    git("fetch", "origin", "main", "--tags")
    trailer = f"EnFlujo-Release-Run: {run_id}"
    runs = git("log", "origin/main", "--format=%H", "--fixed-strings", f"--grep={trailer}").splitlines()
    for revision in runs:
        if trailer in git("show", "-s", "--format=%B", revision).splitlines():
            version = changelog_version(git("show", f"{revision}:{CHANGELOG}"))
            if git("rev-parse", f"{TAG_PREFIX}{version}^{{commit}}") != revision:
                raise ValueError("La etiqueta reservada para esta ejecución cambió.")
            return release_data(version, revision)

    if git("rev-parse", "HEAD") != git("rev-parse", "origin/main"):
        raise ValueError("main avanzó. Inicia la publicación de nuevo sobre la revisión actual.")
    if git("status", "--porcelain"):
        raise ValueError("El checkout de publicación debe estar limpio.")
    choice = increment(git("log", "-1", "--format=%B"), choice)
    if choice is None:
        return {"publish": "false"}

    tags = git("tag", "--merged", "HEAD", "--list", f"{TAG_PREFIX}*").splitlines()
    versions = {tag: version_tuple(tag.removeprefix(TAG_PREFIX)) for tag in tags}
    previous = max(versions, key=versions.get, default=None)
    original = CHANGELOG.read_text(encoding="utf-8")
    base = max(changelog_version(original), previous.removeprefix(TAG_PREFIX) if previous else "0.0.0", key=version_tuple)
    version = next_version(base, choice)
    tag = TAG_PREFIX + version

    # The old test release is only the starting point for the first release notes.
    if previous is None and "v1.0.3-rc2" in git("tag", "--merged", "HEAD").splitlines():
        previous = "v1.0.3-rc2"
    subjects = git("log", "--reverse", "--format=%s", f"{previous}..HEAD" if previous else "HEAD").splitlines()
    changes = []
    for subject in subjects:
        if not subject.startswith("chore(release):"):
            subject = re.sub(r"\[(?:major|minor|patch|skip release)\]", "", subject, flags=re.I).strip()
            if subject and subject not in changes:
                changes.append(subject)
    bullets = "\n".join(f"  * {subject}" for subject in changes or ["Actualización de mantenimiento."])
    date = format_datetime(datetime.now(timezone.utc))
    entry = f"c-gugusse ({EPOCH}{version}) trixie; urgency=medium\n\n{bullets}\n\n -- {BOT}  {date}\n\n"
    CHANGELOG.write_text(entry + original, encoding="utf-8")

    git("add", "--", str(CHANGELOG))
    git("-c", "user.name=github-actions[bot]",
        "-c", "user.email=41898282+github-actions[bot]@users.noreply.github.com",
        "commit", "-m", f"chore(release): {tag} [skip release]\n\n{trailer}")
    revision = git("rev-parse", "HEAD")
    git("tag", tag, revision)
    git("push", "--atomic", "origin", "HEAD:refs/heads/main", f"refs/tags/{tag}")
    return release_data(version, revision)


if __name__ == "__main__":
    result = prepare(os.environ["GITHUB_RUN_ID"], os.environ["INCREMENTO"])
    with open(os.environ["GITHUB_OUTPUT"], "a", encoding="utf-8") as output:
        for key, value in result.items():
            print(f"{key}={value}", file=output)
