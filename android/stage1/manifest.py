#!/usr/bin/env python3
"""Android port, stage 1: AndroidManifest.xml to the binary form an APK needs.

usage: manifest.py AndroidManifest.xml OUT

aapt2 does this too, but Termux's could not read Google's android.jar on a real phone, and this
needs neither. It knows only the attributes below and stops at any other.
The numbers are Android's public, fixed ones (android.R.attr).
"""
import struct
import sys
import xml.etree.ElementTree as ET

ANDROID = "http://schemas.android.com/apk/res/android"
STRING, INT, HEX, BOOL, REF = 0x03, 0x10, 0x11, 0x12, 0x01

CONFIG = {"locale": 0x4, "keyboard": 0x10, "keyboardHidden": 0x20, "navigation": 0x40, "orientation": 0x80,
          "screenLayout": 0x100, "uiMode": 0x200, "screenSize": 0x400, "smallestScreenSize": 0x800,
          "density": 0x1000, "layoutDirection": 0x2000}

# name: (resource number, type, the words it takes)
ATTRS = {
    "theme": (0x01010000, REF, {"@android:style/Theme.NoTitleBar.Fullscreen": 0x01030007}),
    "label": (0x01010001, STRING, None),
    "name": (0x01010003, STRING, None),
    "hasCode": (0x0101000C, BOOL, None),
    "debuggable": (0x0101000F, BOOL, None),
    "exported": (0x01010010, BOOL, None),
    "launchMode": (0x0101001D, INT, {"singleInstance": 3}),
    "screenOrientation": (0x0101001E, INT, {"sensorLandscape": 6}),
    "configChanges": (0x0101001F, HEX, CONFIG),
    "minSdkVersion": (0x0101020C, INT, None),
    "versionCode": (0x0101021B, INT, None),
    "versionName": (0x0101021C, STRING, None),
    "targetSdkVersion": (0x01010270, INT, None),
    "extractNativeLibs": (0x010104EA, BOOL, None),
}
NONE = 0xFFFFFFFF


def value(name, text):
    """(type, number) of an attribute; the number of a string is filled in later"""
    _, kind, words = ATTRS[name]
    if kind == STRING:
        return kind, None
    if kind == BOOL:
        return kind, {"true": NONE, "false": 0}[text]
    if words is None:
        return kind, int(text)
    number = 0
    for word in text.split("|"):
        number |= words[word]
    return kind, number


def chunk(kind, header, body):
    return struct.pack("<HHI", kind, 8 + len(header), 8 + len(header) + len(body)) + header + body


def main(source, target):
    root = ET.parse(source).getroot()

    # The names with a resource number come first, in step with the resource map
    used = {a[len(ANDROID) + 2:] for e in root.iter() for a in e.attrib if a.startswith("{")}
    names = sorted(used, key=lambda n: ATTRS[n][0])
    strings = list(names)
    index = {}

    def s(text, plain=True):
        # A plain string may be the same text as an attribute's name, and then needs its own place
        if not plain:
            return names.index(text)
        if text not in index:
            index[text] = len(strings)
            strings.append(text)
        return index[text]

    nodes = []

    def node(kind, body):
        nodes.append(chunk(kind, struct.pack("<II", 1, NONE), body))

    def element(e):
        attrs = []
        for key, text in e.attrib.items():
            if key.startswith("{"):
                name = key[len(ANDROID) + 2:]
                kind, number = value(name, text)
                raw = s(text) if kind == STRING else NONE
                attrs.append((ATTRS[name][0], struct.pack("<IIIHBBI", s(ANDROID), s(name, False), raw, 8, 0, kind,
                                                         raw if kind == STRING else number)))
            else:
                raw = s(text)
                attrs.append((NONE, struct.pack("<IIIHBBI", NONE, s(key), raw, 8, 0, STRING, raw)))
        attrs.sort(key=lambda a: a[0])  # Android looks them up in this order
        node(0x0102, struct.pack("<IIHHHHHH", NONE, s(e.tag), 20, 20, len(attrs), 0, 0, 0) + b"".join(a[1] for a in attrs))
        for child in e:
            element(child)
        node(0x0103, struct.pack("<II", NONE, s(e.tag)))

    space = struct.pack("<II", s("android"), s(ANDROID))
    node(0x0100, space)
    element(root)
    node(0x0101, space)

    data, offsets = b"", []
    for text in strings:
        offsets.append(len(data))
        units = text.encode("utf-16-le")
        data += struct.pack("<H", len(units) // 2) + units + b"\0\0"
    data += b"\0" * (-len(data) % 4)
    pool = chunk(0x0001, struct.pack("<IIIII", len(strings), 0, 0, 28 + 4 * len(strings), 0),
                 struct.pack("<%dI" % len(offsets), *offsets) + data)
    numbers = chunk(0x0180, b"", b"".join(struct.pack("<I", ATTRS[n][0]) for n in names))
    with open(target, "wb") as f:
        f.write(chunk(0x0003, b"", pool + numbers + b"".join(nodes)))


main(*sys.argv[1:])
