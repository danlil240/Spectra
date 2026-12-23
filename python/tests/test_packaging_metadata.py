#!/usr/bin/env python3
"""Tests for packaging metadata used by release wheel builds."""
from pathlib import Path

try:
    import tomllib
except ModuleNotFoundError:  # pragma: no cover - Python < 3.11
    import tomli as tomllib


ROOT = Path(__file__).resolve().parents[2]


def _requirement_name(requirement):
    name = requirement.split(";", 1)[0].split("[", 1)[0]
    for separator in ("==", ">=", "<=", "~=", "!=", ">", "<"):
        name = name.split(separator, 1)[0]
    return name.strip().lower().replace("_", "-")


def test_root_build_requirements_include_icon_generator_dependencies():
    icon_generator = ROOT / "cmake" / "generate_hicolor_icons.py"
    pyproject = tomllib.loads((ROOT / "pyproject.toml").read_text())

    assert "from PIL import Image" in icon_generator.read_text()

    requirements = pyproject["build-system"]["requires"]
    requirement_names = {_requirement_name(requirement) for requirement in requirements}
    assert "pillow" in requirement_names


def _pyproject():
    return tomllib.loads((ROOT / "pyproject.toml").read_text())


def test_single_python_project_definition():
    # The root pyproject.toml is the only packaging definition (no drift).
    assert not (ROOT / "python" / "pyproject.toml").exists()
    assert not (ROOT / "python" / "VERSION").exists()


def test_version_comes_from_version_txt():
    import re

    project = _pyproject()
    assert "version" in project["project"]["dynamic"]
    meta = project["tool"]["scikit-build"]["metadata"]["version"]
    assert meta["input"] == "version.txt"
    version_txt = (ROOT / "version.txt").read_text().strip()
    match = re.search(meta["regex"], version_txt)
    assert match and match.group("value") == version_txt


def test_runtime_dependencies_declared():
    deps = {_requirement_name(r) for r in _pyproject()["project"]["dependencies"]}
    # spectra/_codec_fb.py imports flatbuffers unconditionally
    assert "flatbuffers" in deps


def test_notebook_extra_declared():
    extras = _pyproject()["project"]["optional-dependencies"]
    names = {_requirement_name(r) for r in extras["notebook"]}
    assert {"anywidget", "pillow"} <= names


def test_notebook_widget_assets_ship_in_the_package():
    pkg = ROOT / "python" / "spectra"
    assert (pkg / "_notebook_canvas.js").is_file()
    assert (pkg / "_notebook_canvas.css").is_file()
    assert "export default" in (pkg / "_notebook_canvas.js").read_text()


def test_linux_wheels_bundle_the_embed_runtime():
    skb = _pyproject()["tool"]["scikit-build"]
    linux = [o for o in skb.get("overrides", []) if o.get("if", {}).get("platform-system") == "linux"]
    assert any(
        "-DSPECTRA_BUILD_EMBED_SHARED=ON" in o.get("cmake", {}).get("args", [])
        and o.get("inherit", {}).get("cmake", {}).get("args") == "append"
        for o in linux
    )
    cmake = (ROOT / "CMakeLists.txt").read_text()
    assert "add_library(spectra_wheel SHARED" in cmake
    assert "install(TARGETS spectra_wheel LIBRARY DESTINATION spectra/_lib COMPONENT python_wheel)" in cmake
    assert 'INSTALL_RPATH "$ORIGIN/../_lib"' in cmake
    assert _pyproject()["project"]["scripts"]["spectra"] == "spectra._cli:app_main"


def test_macos_and_windows_wheels_bundle_the_embed_library():
    skb = _pyproject()["tool"]["scikit-build"]
    args = {
        o["if"]["platform-system"]: o["cmake"]["args"]
        for o in skb["overrides"]
        if o["inherit"]["cmake"]["args"] == "append"
    }
    assert args["darwin"] == ["-DSPECTRA_BUILD_EMBED_SHARED=ON"]
    # The daemon does not run on Windows: a bundled one would only fail to start.
    assert args["win32"] == ["-DSPECTRA_BUILD_EMBED_SHARED=ON", "-DSPECTRA_BUILD_APPS=OFF"]


def test_wheel_installs_only_python_component():
    skb = _pyproject()["tool"]["scikit-build"]
    assert skb["install"]["components"] == ["python_wheel"]
    assert "install-dir" not in skb.get("wheel", {})
    cmake = (ROOT / "CMakeLists.txt").read_text()
    assert "COMPONENT python_wheel" in cmake
    wheel_block = cmake[cmake.index("foreach(_spectra_wheel_bin"):]
    wheel_block = wheel_block[: wheel_block.index("endforeach()")]
    assert "spectra-app" in wheel_block
    assert "spectra-backend" in wheel_block and "spectra-window" in wheel_block
    assert "DESTINATION spectra/_bin" in wheel_block
