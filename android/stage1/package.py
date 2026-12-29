#!/usr/bin/env python3
"""Android port, stage 1: packs and signs the APK.

usage: package.py KEY_FOLDER OUT.apk NAME=FILE...

Google's apksigner needs Java, and Termux's Java aborts on some phones with a new Android
(termux-packages issue 32788). This makes the same "APK Signature Scheme v2" with Python and openssl:
https://source.android.com/docs/security/features/apksigning/v2
The key is made on the phone, for this test only, and kept: a newer APK installs over the older one.
"""
import hashlib
import os
import struct
import subprocess
import sys
import zipfile

RSA_SHA256 = 0x0103
CHUNK = 1 << 20


def openssl(*args, data=None):
    run = subprocess.run(["openssl", *args], input=data, stdout=subprocess.PIPE, stderr=subprocess.PIPE)
    if run.returncode != 0:
        raise SystemExit("openssl %s failed (%d):\n%s" % (args[0], run.returncode, run.stderr.decode(errors="replace")))
    return run.stdout


def sized(*parts):
    """The parts together, after their length"""
    body = b"".join(parts)
    return struct.pack("<I", len(body)) + body


def digest(sections):
    chunks = []
    for section in sections:
        for at in range(0, len(section), CHUNK):
            piece = section[at:at + CHUNK]
            chunks.append(hashlib.sha256(b"\xa5" + struct.pack("<I", len(piece)) + piece).digest())
    return hashlib.sha256(b"\x5a" + struct.pack("<I", len(chunks)) + b"".join(chunks)).digest()


def main(folder, out, *items):
    key, cert = os.path.join(folder, "test-key.pem"), os.path.join(folder, "test-cert.pem")
    if not (os.path.exists(key) and os.path.exists(cert)):
        openssl("req", "-x509", "-newkey", "rsa:2048", "-nodes", "-sha256", "-days", "10000",
                "-subj", "/CN=SR2 phone test", "-keyout", key, "-out", cert)

    unsigned = out + ".unsigned"
    with zipfile.ZipFile(unsigned, "w", zipfile.ZIP_DEFLATED) as z:
        for item in items:
            name, file = item.split("=", 1)
            # (the game's data as it is: read faster, and it hardly shrinks)
            z.write(file, name, zipfile.ZIP_STORED if name.startswith("assets/") else zipfile.ZIP_DEFLATED)
    with open(unsigned, "rb") as f:
        data = f.read()
    end = len(data) - 22  # the zip's end record, with no comment
    if data[end:end + 4] != b"PK\5\6":
        raise SystemExit("package.py: unexpected end of the zip")
    directory = struct.unpack("<I", data[end + 16:end + 20])[0]

    # The signature goes before the zip's directory. The digest is over the end record as it is now.
    value = digest([data[:directory], data[directory:end], data[end:]])
    signed = b"".join([
        sized(sized(struct.pack("<I", RSA_SHA256), sized(value))),
        sized(sized(openssl("x509", "-in", cert, "-outform", "DER"))),
        sized(),
    ])
    signature = openssl("dgst", "-sha256", "-sign", key, data=signed)
    public = openssl("pkey", "-in", key, "-pubout", "-outform", "DER")
    signer = sized(sized(signed), sized(sized(struct.pack("<I", RSA_SHA256), sized(signature))), sized(public))
    pair = struct.pack("<I", 0x7109871A) + sized(signer)
    block = struct.pack("<Q", len(pair)) + pair
    size = struct.pack("<Q", len(block) + 24)
    block = size + block + size + b"APK Sig Block 42"

    record = data[end:end + 16] + struct.pack("<I", directory + len(block)) + data[end + 20:]
    with open(out, "wb") as f:
        f.write(data[:directory] + block + data[directory:end] + record)


main(*sys.argv[1:])
