"""Write a stored smoke fixture in the v1 pack format; uses real BLAKE3 hashes."""
import struct
import subprocess
import sys
from pathlib import Path

manifest = b'{"app":{"id":"dev.tureen.smoke","name":"Smoke","version":"1.0.0"}}'
files = {
    b'index.html': b'<!doctype html><p>Loading</p><script src="/test.js"></script>',
    b'test.js': b'__tureen.invoke("app.getInfo",{}).catch(e=>{if(e.code==="E_PERMISSION_DENIED")'
                b'document.querySelector("p").textContent="Native policy active"});',
}
index = bytearray()
data = bytearray()
for name, body in sorted(files.items()):
    digest = subprocess.check_output(["b3sum", "--raw"], input=body)
    index.extend(struct.pack("<H", len(name)) + name)
    index.extend(struct.pack("<BQQQ", 0, len(data), len(body), len(body)) + digest)
    data.extend(body)
Path(sys.argv[1]).write_bytes(b"TUREENPK" + struct.pack("<III", 1, len(files), len(manifest))
                              + manifest + index + data)
