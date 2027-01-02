#!/usr/bin/env python3
"""Build a self-contained PEP 427 Python wheel bundling libcrux (stdlib only)."""

from __future__ import annotations

import argparse
import base64
import csv
import hashlib
import io
import re
import stat
import zipfile
from pathlib import Path

_ALLOWED_LIB_NAMES = frozenset({"libcrux.so", "libcrux.dylib", "crux.dll", "libcrux.dll"})
_CHUNK_SIZE = 64 * 1024
_FIXED_DATE_TIME = (1980, 1, 1, 0, 0, 0)
_REPO_RAW_BASE = "https://raw.githubusercontent.com/Zetaforeal/Crux/main/"
_REPO_BLOB_BASE = "https://github.com/Zetaforeal/Crux/blob/main/"


def _rewrite_readme_urls_for_pypi(markdown: str) -> str:
    """Convert repo-relative image/doc paths to absolute GitHub URLs for PyPI rendering."""
    def _rewrite_img(m: re.Match[str]) -> str:
        prefix, url, suffix = m.group(1), m.group(2), m.group(3)
        if url.startswith(("http://", "https://", "#")):
            return m.group(0)
        return f"{prefix}{_REPO_RAW_BASE}{url.lstrip('./')}{suffix}"

    def _rewrite_link(m: re.Match[str]) -> str:
        label, url = m.group(1), m.group(2)
        if url.startswith(("http://", "https://", "#", "mailto:")):
            return m.group(0)
        return f"[{label}]({_REPO_BLOB_BASE}{url.lstrip('./')})"

    markdown = re.sub(r'(<img\b[^>]*\bsrc=["\'])([^"\']+)(["\'])', _rewrite_img, markdown)
    markdown = re.sub(r'\[([^\]]+)\]\(([^)]+)\)', _rewrite_link, markdown)
    return markdown


def _normalize_version(raw: str) -> str:
    ver = raw.strip()
    if ver[:1] in ("v", "V"):
        ver = ver[1:]
    if not re.fullmatch(r"[0-9]+(\.[0-9]+)*((a|b|rc)[0-9]+)?(\.post[0-9]+)?(\.dev[0-9]+)?", ver):
        raise ValueError(f"Invalid PEP 440 version: {raw!r}")
    return ver


def _validate_platform_tag(platform_tag: str) -> str:
    if not re.fullmatch(r"[a-z0-9_]+", platform_tag):
        raise ValueError(f"Invalid PEP 425 platform tag: {platform_tag!r}")
    return platform_tag


def _sha256_b64(digest_bytes: bytes) -> str:
    return base64.urlsafe_b64encode(digest_bytes).rstrip(b"=").decode("ascii")


def _make_zip_info(arcname: str, mode: int) -> zipfile.ZipInfo:
    zi = zipfile.ZipInfo(arcname, date_time=_FIXED_DATE_TIME)
    zi.compress_type = zipfile.ZIP_DEFLATED
    zi.create_system = 3  # Unix
    zi.external_attr = (stat.S_IFREG | mode) << 16
    return zi


def build_wheel(version: str, platform_tag: str, lib_path: Path, out_dir: Path) -> Path:
    ver = _normalize_version(version)
    plat = _validate_platform_tag(platform_tag)
    if not lib_path.is_file():
        raise FileNotFoundError(f"Shared library not found: {lib_path}")
    if lib_path.name not in _ALLOWED_LIB_NAMES:
        raise ValueError(f"Unexpected shared library filename: {lib_path.name!r}")

    script_dir = Path(__file__).resolve().parent
    repo_root = script_dir.parents[1]
    binding_src = script_dir / "crux.py"
    readme_src = repo_root / "README.md"
    license_src = repo_root / "LICENSE"
    third_party_licenses_src = repo_root / "THIRD_PARTY_LICENSES"

    dist_name = "crux_tui"
    dist_info = f"{dist_name}-{ver}.dist-info"
    tag = f"py3-none-{plat}"
    out_dir.mkdir(parents=True, exist_ok=True)
    wheel_path = (out_dir / f"{dist_name}-{ver}-{tag}.whl").resolve()
    if wheel_path.parent != out_dir.resolve():
        raise ValueError(f"Wheel path escapes output directory: {wheel_path}")

    readme_text = (
        _rewrite_readme_urls_for_pypi(readme_src.read_text(encoding="utf-8"))
        if readme_src.is_file()
        else ""
    )
    metadata = (
        "Metadata-Version: 2.1\n"
        "Name: crux-tui\n"
        f"Version: {ver}\n"
        "Summary: A modern, high-performance TUI application framework (C++20 / C11 ABI / Python / Go / Rust)\n"
        "Home-page: https://github.com/Zetaforeal/Crux\n"
        "Project-URL: Homepage, https://github.com/Zetaforeal/Crux\n"
        "Project-URL: Repository, https://github.com/Zetaforeal/Crux\n"
        "Project-URL: Issues, https://github.com/Zetaforeal/Crux/issues\n"
        "License: MIT\n"
        "Keywords: tui,cli,terminal,console,command-line,autocomplete,ftxui\n"
        "Classifier: Development Status :: 4 - Beta\n"
        "Classifier: Environment :: Console\n"
        "Classifier: Intended Audience :: Developers\n"
        "Classifier: License :: OSI Approved :: MIT License\n"
        "Classifier: Operating System :: MacOS\n"
        "Classifier: Operating System :: Microsoft :: Windows\n"
        "Classifier: Operating System :: POSIX :: Linux\n"
        "Classifier: Programming Language :: C\n"
        "Classifier: Programming Language :: C++\n"
        "Classifier: Programming Language :: Python :: 3\n"
        "Classifier: Programming Language :: Python :: 3.8\n"
        "Classifier: Programming Language :: Python :: 3.9\n"
        "Classifier: Programming Language :: Python :: 3.10\n"
        "Classifier: Programming Language :: Python :: 3.11\n"
        "Classifier: Programming Language :: Python :: 3.12\n"
        "Classifier: Programming Language :: Python :: 3.13\n"
        "Classifier: Topic :: Software Development :: User Interfaces\n"
        "Classifier: Topic :: Terminals\n"
        "Requires-Python: >=3.8\n"
        "Description-Content-Type: text/markdown\n"
        "\n"
        f"{readme_text}"
    ).encode("utf-8")

    wheel_meta = (
        "Wheel-Version: 1.0\n"
        "Generator: crux-build-wheel\n"
        "Root-Is-Purelib: false\n"
        f"Tag: {tag}\n"
    ).encode("utf-8")

    record_rows: list[tuple[str, str, str]] = []
    with zipfile.ZipFile(wheel_path, "w", compression=zipfile.ZIP_DEFLATED, compresslevel=9) as zf:
        def write_bytes(arcname: str, data: bytes, mode: int = 0o644) -> None:
            zf.writestr(_make_zip_info(arcname, mode), data)
            record_rows.append((arcname, f"sha256={_sha256_b64(hashlib.sha256(data).digest())}", str(len(data))))

        def write_file(arcname: str, src: Path, mode: int = 0o644) -> None:
            hasher = hashlib.sha256()
            size = 0
            with src.open("rb") as rf, zf.open(_make_zip_info(arcname, mode), "w") as wf:
                while chunk := rf.read(_CHUNK_SIZE):
                    wf.write(chunk)
                    hasher.update(chunk)
                    size += len(chunk)
            record_rows.append((arcname, f"sha256={_sha256_b64(hasher.digest())}", str(size)))

        write_file("crux/__init__.py", binding_src, 0o644)
        write_bytes("crux/py.typed", b"", 0o644)
        write_file(f"crux/_libs/{lib_path.name}", lib_path, 0o755)
        write_bytes(f"{dist_info}/METADATA", metadata, 0o644)
        write_bytes(f"{dist_info}/WHEEL", wheel_meta, 0o644)
        if license_src.is_file():
            write_file(f"{dist_info}/LICENSE", license_src, 0o644)
        if third_party_licenses_src.is_file():
            write_file(f"{dist_info}/THIRD_PARTY_LICENSES", third_party_licenses_src, 0o644)

        record_name = f"{dist_info}/RECORD"
        record_rows.append((record_name, "", ""))
        buf = io.StringIO()
        writer = csv.writer(buf, lineterminator="\n")
        writer.writerows(record_rows)
        zf.writestr(_make_zip_info(record_name, 0o644), buf.getvalue().encode("utf-8"))

    return wheel_path


def main() -> int:
    parser = argparse.ArgumentParser(description="Build a Crux Python wheel bundling libcrux.")
    parser.add_argument("--version", required=True, help="Release version (e.g. 0.1.0 or v0.1.0)")
    parser.add_argument("--platform-tag", required=True, help="PEP 425 platform tag (e.g. linux_x86_64)")
    parser.add_argument("--lib", required=True, type=Path, help="Path to libcrux.so / libcrux.dylib")
    parser.add_argument("--out-dir", default=Path("dist"), type=Path, help="Output directory")
    args = parser.parse_args()

    wheel = build_wheel(args.version, args.platform_tag, args.lib, args.out_dir)
    print(wheel)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
