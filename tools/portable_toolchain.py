"""Microsoft's C++ compiler, CMake and Ninja in one folder, for a Windows PC without Visual Studio.

The compiler, its C++ runtime and the Windows SDK pieces the game's build needs are packages of the Build
Tools' "Desktop development with C++", the ones the Visual Studio Installer would install: they are read from
Microsoft's channel manifest, downloaded from Microsoft's servers and checked against the SHA-256 the manifest
gives. Nothing is installed: no administrator rights, no registry, nothing outside the folder. Deleting the
folder removes it all. tools/install.py --download-compiler uses it; Python's standard library only.

Clang and Ninja, in a folder of their own, build the game for everyone, with Visual Studio or without: in a
fifth of the time and a sixteenth of the memory of Microsoft's compiler, and the game runs faster. Clang is
Microsoft's package too ("C++ Clang Compiler for Windows").

    python tools/portable_toolchain.py <folder>      Clang and Ninja into <folder>
"""
from __future__ import annotations

import hashlib
from concurrent.futures import ThreadPoolExecutor
import http.client
import io
import json
import os
from pathlib import Path
import re
import shutil
import sys
import urllib.parse
import urllib.request
import zipfile
import zlib

import processes

CHANNEL = "https://aka.ms/vs/18/stable/channel"  # Visual Studio 2026, as on the PC the project is developed on
WORKLOAD = "Microsoft.VisualStudio.Workload.VCTools"  # the Build Tools' "Desktop development with C++"
# Under Microsoft.VC.<version>: the x64 compiler for x64 programs and its messages, the C++ library's headers
# and libraries (oldnames.lib is in the Store package), and the runtime DLLs the game gets next to it.
MSVC_PACKAGES = ("Tools.HostX64.TargetX64.base", "Tools.HostX64.TargetX64.Res.base", "CRT.Headers.base",
                 "CRT.x64.Desktop.base", "CRT.x64.Store.base", "CRT.Redist.X64.base")
# The Windows SDK installers with the headers, the x64 libraries, the Universal CRT, rc.exe and mt.exe. The
# headers are spread over several: the "x86" ones hold those of every processor (windowsx.h, dwmapi.h...).
SDK_MSIS = ("Windows SDK for Windows Store Apps Tools", "Windows SDK for Windows Store Apps Headers",
            "Windows SDK for Windows Store Apps Headers OnecoreUap", "Windows SDK Desktop Headers x86",
            "Windows SDK Desktop Headers x64", "Windows SDK OnecoreUap Headers x86", "Windows SDK OnecoreUap Headers x64",
            "Windows SDK for Windows Store Apps Libs", "Windows SDK Desktop Libs x64",
            "Universal CRT Headers Libraries and Sources")
CMAKE = ("https://github.com/Kitware/CMake/releases/download/v4.3.6/cmake-4.3.6-windows-x86_64.zip",
         "570a0d6e1f84fda24b8cb5bb96465b164726c7c066ba44cdadd136ebcb8bf7bd")
NINJA = ("https://github.com/ninja-build/ninja/releases/download/v1.13.2/ninja-win.zip",
         "07fc8261b42b20e71d1720b39068c2e14ffcee6396b76fb7a795fb460b78dc65")
# Clang 22.1.3, of Visual Studio 2026 18.11. The package is 1.6 GB, for every processor and with tools the build
# does not use: only the files below are read from it, with range requests. The SHA-256 is of their list (clang_list).
# One version for everyone: the game's profile (data/clang.profdata) is this one's.
CLANG = ("https://download.visualstudio.microsoft.com/download/pr/bdec20b7-0e97-46dd-9466-83c141d4ada3/"
         "3fada6189e208436d51d0eb746f241d66281714fa2bbb3f6b2dff5036729017c/payload.vsix",
         "cde2fe380faf239ab189e425836aced0e75ed3d27bdd1f2d5762ab57f413ee95")
CLANG_FOLDER = "Contents/VC/Tools/Llvm/x64/"
CLANG_FILES = re.compile(r"bin/(clang-cl|lld-link|llvm-lib)\.exe|lib/clang/\d+/include/.+")
CLANG_MB = 75
CLANG_DISK_BYTES = 215_000_000
DOWNLOAD_MB = 500  # measured with the packages above (MSVC 14.52, SDK 10.0.26100), manifests included
DISK_BYTES = 1_300_000_000  # 1.25 GB measured once unpacked and pruned
RECORD = "toolchain.json"  # written last: the folder is complete


def opened(request: urllib.request.Request) -> http.client.HTTPResponse:
    try:
        return urllib.request.urlopen(request, timeout=120)
    except http.client.HTTPException as error:  # not an OSError, unlike everything else a bad connection raises
        raise OSError(f"{urllib.parse.urlsplit(request.full_url).hostname} gave a bad answer: {error}") from error


def read_all(response: http.client.HTTPResponse) -> bytes:
    try:
        return response.read()
    except http.client.HTTPException as error:
        raise OSError(f"the download from {urllib.parse.urlsplit(response.url).hostname} was cut: {error}") from error


def fetch(url: str) -> bytes:
    request = urllib.request.Request(url, headers={"User-Agent": "BurnoutDominatorReversed-installer"})
    with opened(request) as response:
        return read_all(response)


def checked(url: str, sha256: str) -> bytes:
    data = fetch(url)
    if hashlib.sha256(data).hexdigest() != sha256.lower():
        raise ValueError(f"{url} does not match its SHA-256. Try again later.")
    return data


def channel_item(channel: dict, name: str) -> dict:
    return next(item for item in channel["channelItems"] if item["id"] == name)


def licence(channel: dict | None = None) -> str:
    """The Build Tools' licence terms, the page the Visual Studio Installer links to."""
    product = channel_item(channel or json.loads(fetch(CHANNEL)), "Microsoft.VisualStudio.Product.BuildTools")
    return next(text["license"] for text in product["localizedResources"] if text["language"].lower() == "en-us")


def package(packages: dict, name: str) -> dict:
    """The language-neutral or English variant of a package."""
    return next(p for p in packages[name.lower()] if p.get("language", "neutral").lower() in ("neutral", "en-us"))


def select(manifest: dict) -> tuple[list[dict], list[dict], list[dict]]:
    """(compiler VSIX payloads, Windows SDK MSI payloads, the SDK's CAB payloads, among which the MSIs pick theirs)."""
    packages: dict[str, list] = {}
    for item in manifest["packages"]:
        packages.setdefault(item["id"].lower(), []).append(item)
    # The compiler version the Installer would choose: the one the default x64 tools depend on.
    tools = package(packages, "Microsoft.VisualCpp.Tools.HostX64.TargetX64")["dependencies"]
    version = next(m[1] for m in map(re.compile(r"Microsoft\.VC\.([\d.]+)\.Tools\.HostX64\.TargetX64\.base", re.I).fullmatch, tools) if m)
    msvc = [p for name in MSVC_PACKAGES for p in package(packages, f"Microsoft.VC.{version}.{name}")["payloads"]]
    # The Windows SDK the workload recommends, as the Installer does.
    workload = package(packages, WORKLOAD)["dependencies"]
    component = next(name for name, kind in workload.items()
                     if re.fullmatch(r"Microsoft\.VisualStudio\.Component\.Windows1[01]SDK\.\d+", name)
                     and isinstance(kind, dict) and kind.get("type") == "Recommended")
    sdk = package(packages, next(iter(package(packages, component)["dependencies"])))["payloads"]
    name = {p["fileName"].replace("\\", "/"): p for p in sdk}
    msis = [name[f"Installers/{msi}-x86_en-us.msi"] for msi in SDK_MSIS]
    cabs = [p for p in sdk if p["fileName"].lower().endswith(".cab")]
    return msvc, msis, cabs


def cabs_of(msi: bytes, cabs: list[dict]) -> list[dict]:
    """The CAB files an MSI names: msiexec reads them from the MSI's folder."""
    return [cab for cab in cabs if Path(cab["fileName"].replace("\\", "/")).name.encode() in msi]


def unzip(data: bytes, target: Path, prefix: str) -> None:
    """The archive's files under `prefix` (a VSIX keeps them in Contents/), written below `target`."""
    with zipfile.ZipFile(io.BytesIO(data)) as archive:
        for entry in archive.infolist():
            name = urllib.parse.unquote(entry.filename)  # VSIX part names are URL-encoded
            if entry.is_dir() or not name.startswith(prefix):
                continue
            path = (target / name[len(prefix):]).resolve()
            if target.resolve() not in path.parents:
                raise ValueError(f"unsafe path in an archive: {entry.filename}")
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_bytes(archive.read(entry))


def size(payloads: list[dict]) -> str:
    return f"{sum(p.get('size', 0) for p in payloads) / 1e6:.0f} MB"


def download(folder: Path, say=print) -> None:
    """Fill `folder` (absent or empty) with the compiler, the Windows SDK pieces, CMake and Ninja."""
    channel = json.loads(fetch(CHANNEL))
    # Its own signature covers the package manifest (its SHA-256 in the channel is of another encoding);
    # both come over HTTPS from Microsoft, and every package below is checked against the manifest.
    manifest = json.loads(fetch(channel_item(channel, "Microsoft.VisualStudio.Manifests.VisualStudio")["payloads"][0]["url"]))
    msvc, msis, cabs = select(manifest)
    say(f"Microsoft's licence terms for the Build Tools: {licence(channel)}")
    folder.mkdir(parents=True, exist_ok=True)
    say(f"The C++ compiler ({size(msvc)})")
    for payload in msvc:
        unzip(checked(payload["url"], payload["sha256"]), folder, "Contents/")
    # The compiler starts it to send telemetry; it outlives the build and keeps the folder from being deleted.
    for telemetry in folder.glob("VC/Tools/MSVC/*/bin/Hostx64/x64/vctip.exe"):
        telemetry.unlink()
    installers = folder / "installers"
    installers.mkdir()
    needed = []
    for payload in msis:
        data = checked(payload["url"], payload["sha256"])
        (installers / Path(payload["fileName"].replace("\\", "/")).name).write_bytes(data)
        needed += [cab for cab in cabs_of(data, cabs) if cab not in needed]
    say(f"The Windows SDK ({size(msis + needed)})")
    for payload in needed:
        (installers / Path(payload["fileName"].replace("\\", "/")).name).write_bytes(checked(payload["url"], payload["sha256"]))
    for msi in sorted(installers.glob("*.msi")):
        # An administrative installation only unpacks the files: no elevation, nothing registered.
        code = processes.run(f'msiexec.exe /a "{msi}" /qn TARGETDIR="{folder}"').returncode
        if code:
            raise OSError(f"msiexec could not unpack {msi.name} (code {code})")
        (folder / msi.name).unlink(missing_ok=True)  # the copy an administrative installation leaves
    shutil.rmtree(installers)
    # Libraries and tools for other processors, and DirectX debug layers: a third of the SDK's size.
    kits = folder / "Windows Kits" / "10"
    for unused in [*kits.glob("Lib/*/*/x86"), *kits.glob("Lib/*/*/arm64"), *kits.glob("bin/*/x86"), *kits.glob("bin/*/arm64"),
                   kits / "Redist"]:
        shutil.rmtree(unused)
    say("CMake and Ninja")
    unzip(checked(*CMAKE), folder / "cmake", Path(CMAKE[0]).stem + "/")
    unzip(checked(*NINJA), folder / "cmake" / "bin", "")
    msvc_version = next((folder / "VC" / "Tools" / "MSVC").iterdir()).name
    sdk_version = max(p.name for p in (folder / "Windows Kits" / "10" / "Include").iterdir())
    (folder / RECORD).write_text(json.dumps({"msvc": msvc_version, "sdk": sdk_version, "cmake": CMAKE[0], "ninja": NINJA[0]},
                                            indent=2) + "\n", encoding="utf-8")


def ready(folder: Path) -> bool:
    return (folder / RECORD).is_file()


def environment(folder: Path, path: str) -> dict[str, str]:
    """What vcvars64.bat would set for this folder's compiler, with CMake and Ninja put in front of `path`."""
    record = json.loads((folder / RECORD).read_text(encoding="utf-8"))
    msvc, kits, sdk = folder / "VC" / "Tools" / "MSVC" / record["msvc"], folder / "Windows Kits" / "10", record["sdk"]
    cl = msvc / "bin" / "Hostx64" / "x64" / "cl.exe"
    join = lambda paths: os.pathsep.join(str(p) for p in paths)  # noqa: E731
    runtime = sorted({dll.parent for dll in runtime_dlls(folder)})  # for ps2_recomp and the tests the build runs
    return {"PATH": join([cl.parent, kits / "bin" / sdk / "x64", folder / "cmake" / "bin", *runtime])
                    + (os.pathsep + path if path else ""),
            "INCLUDE": join([msvc / "include"] + [kits / "Include" / sdk / part for part in ("ucrt", "shared", "um", "winrt", "cppwinrt")]),
            "LIB": join([msvc / "lib" / "x64", kits / "Lib" / sdk / "ucrt" / "x64", kits / "Lib" / sdk / "um" / "x64"]),
            # CMake takes the compiler from these, whatever other compiler PATH holds.
            "CC": str(cl), "CXX": str(cl)}


def studio_environment(studio: Path) -> dict[str, str]:
    """What Visual Studio's vcvars64.bat sets, with the names in capitals as in os.environ."""
    script = studio / "VC" / "Auxiliary" / "Build" / "vcvars64.bat"
    listing = processes.run(f'cmd.exe /u /d /s /c ""{script}" >nul 2>&1 && set"', capture_output=True).stdout.decode("utf-16-le")
    environment = {name.upper(): value for name, separator, value in (line.partition("=") for line in listing.splitlines()) if name}
    if "INCLUDE" not in environment:
        raise OSError(f"{script} did not work")
    return environment


def fetch_range(url: str, start: int, end: int) -> bytes:
    """Bytes start to end (excluded) of a file."""
    request = urllib.request.Request(url, headers={"User-Agent": "BurnoutDominatorReversed-installer", "Range": f"bytes={start}-{end - 1}"})
    with opened(request) as response:
        if response.status != 206:
            raise OSError(f"{urllib.parse.urlsplit(url).hostname} cannot send a part of a file")
        return read_all(response)


class RemoteFile(io.RawIOBase):
    """A file on a server, for zipfile to read an archive's directory without the archive."""

    def __init__(self, url: str) -> None:
        self.url, self.at = url, 0
        with opened(urllib.request.Request(url, method="HEAD")) as response:
            self.size = int(response.headers["Content-Length"])

    def readable(self) -> bool:
        return True

    def seekable(self) -> bool:
        return True

    def tell(self) -> int:
        return self.at

    def seek(self, offset: int, whence: int = 0) -> int:
        self.at = offset + (0, self.at, self.size)[whence]
        return self.at

    def readinto(self, buffer) -> int:
        end = min(self.at + len(buffer), self.size)
        if end <= self.at:
            return 0
        data = fetch_range(self.url, self.at, end)
        buffer[:len(data)] = data
        self.at += len(data)
        return len(data)


def read_remotely(url: str, entry: zipfile.ZipInfo) -> bytes:
    """One file of an archive on a server."""
    # Its data follows a header of 30 bytes, its name and an extra field, whose size may not be the directory's.
    data = fetch_range(url, entry.header_offset, entry.header_offset + 30 + len(entry.filename) + 1024 + entry.compress_size)
    start = 30 + int.from_bytes(data[26:28], "little") + int.from_bytes(data[28:30], "little")
    packed = data[start:start + entry.compress_size]
    return zlib.decompress(packed, -zlib.MAX_WBITS) if entry.compress_type == zipfile.ZIP_DEFLATED else packed


def clang_list(files: dict[str, bytes]) -> str:
    """The SHA-256 of a list of files: a line for each, its name and its own SHA-256."""
    lines = "".join(f"{name} {hashlib.sha256(files[name]).hexdigest()}\n" for name in sorted(files))
    return hashlib.sha256(lines.encode()).hexdigest()


def download_clang(folder: Path) -> None:
    """Fill `folder` (absent or empty) with Clang, its linker and Ninja."""
    url, sha256 = CLANG
    with zipfile.ZipFile(io.BufferedReader(RemoteFile(url), 1 << 18)) as archive:
        entries = {name.removeprefix(CLANG_FOLDER): entry for entry in archive.infolist()
                   if (name := urllib.parse.unquote(entry.filename)).startswith(CLANG_FOLDER)}
    names = [name for name in entries if CLANG_FILES.fullmatch(name)]
    with ThreadPoolExecutor(8) as pool:
        files = dict(zip(names, pool.map(lambda name: read_remotely(url, entries[name]), names)))
    if clang_list(files) != sha256:
        raise ValueError("Clang does not match its SHA-256. Try again later.")
    for name, data in files.items():  # their names are those of the list the SHA-256 covers
        path = folder / name
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_bytes(data)
    unzip(checked(*NINJA), folder / "bin", "")
    (folder / RECORD).write_text(json.dumps({"clang": url, "ninja": NINJA[0]}, indent=2) + "\n", encoding="utf-8")


def clang_ready(folder: Path) -> bool:
    """Whether the folder holds this version of Clang, complete."""
    try:
        return json.loads((folder / RECORD).read_text(encoding="utf-8")) == {"clang": CLANG[0], "ninja": NINJA[0]}
    except (OSError, ValueError):
        return False


def clang_environment(folder: Path, environment: dict[str, str]) -> dict[str, str]:
    """`environment`, a Microsoft compiler's (its C++ library, the Windows SDK), for a build with Clang and Ninja."""
    compiler = str(folder / "bin" / "clang-cl.exe")
    return {**environment, "PATH": str(folder / "bin") + os.pathsep + environment.get("PATH", ""), "CC": compiler, "CXX": compiler}


def check_clang(folder: Path, environment: dict[str, str]) -> None:
    """Compile and link a small program: a C++ library newer than Clang refuses it, for example."""
    trial = folder / "trial"
    trial.mkdir(exist_ok=True)
    source = trial / "trial.cpp"
    source.write_text("#include <string>\n#include <thread>\nint main() { return std::to_string(std::thread::hardware_concurrency()).empty(); }\n",
                      encoding="utf-8")
    result = processes.run([environment["CXX"], "/nologo", "/std:c++20", "/EHsc", "/MD", "-fuse-ld=lld", source.name, "/link", "/OUT:trial.exe"],
                           cwd=trial, env=environment, capture_output=True, text=True, encoding="utf-8", errors="replace")
    shutil.rmtree(trial, ignore_errors=True)
    if result.returncode:
        raise OSError("a test program does not compile: " + (result.stdout + result.stderr).strip()[:500])


def runtime_dlls(folder: Path) -> list[Path]:
    """The C++ runtime DLLs (vcruntime140.dll, msvcp140.dll...) the programs built here need."""
    return sorted((folder / "VC" / "Redist" / "MSVC").glob("*/x64/Microsoft.VC*.CRT/*.dll"))


if __name__ == "__main__":
    download_clang(Path(sys.argv[1]))
