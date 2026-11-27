"""Prepare the platform release download."""

import hashlib
from pathlib import Path
import struct
import sys
import zipfile

root = Path(__file__).resolve().parents[2]
platform = sys.argv[1]
windows = platform == "windows-x86"
assert platform in ("windows-x86", "linux-x86")
binary = root / ("build/Release/Addon-HTTP.dll" if windows else "build/Addon-HTTP.so")
data = binary.read_bytes()
if windows:
    assert data[:2] == b"MZ"
    offset = struct.unpack_from("<I", data, 0x3C)[0]
    assert data[offset:offset + 4] == b"PE\0\0" and struct.unpack_from("<H", data, offset + 4)[0] == 0x14C
else:
    assert data[:5] == b"\x7fELF\x01" and struct.unpack_from("<H", data, 18)[0] == 3

output = root / "dist"
output.mkdir(exist_ok=True)
archive = output / ("Addon-HTTP-" + platform + ".zip")
files = [binary, root / "README.md", root / "LICENSE", root / "docs/API.md", root / "examples/http.lua"]
with zipfile.ZipFile(archive, "w", zipfile.ZIP_DEFLATED) as package:
    for path in files:
        package.write(path, binary.name if path == binary else path.relative_to(root).as_posix())

checksum = hashlib.sha256(archive.read_bytes()).hexdigest()
(output / (archive.name + ".sha256")).write_text(checksum + "  " + archive.name + "\n", encoding="utf-8")
print("Packaged", archive.name)
