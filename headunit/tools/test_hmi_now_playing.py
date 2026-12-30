#!/usr/bin/env python3
"""Validate the CarLife+ HMI Now Playing page XML/TextDB wiring (stdlib only)."""

import os
import sys
import zipfile
import xml.etree.ElementTree as ET


ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), ".."))
XML_PATH = os.path.join(ROOT, "hmi_assets", "NbtCarlink.xml")
TEXTS_ZIP = os.path.join(ROOT, "hmi_assets", "NbtCarlink_ALL_Texts.zip")


def fail(msg):
    print("FAIL:", msg)
    sys.exit(1)


def main():
    tree = ET.parse(XML_PATH)
    app = tree.getroot().find("pluginApp")
    if app is None:
        fail("pluginApp element missing")

    actions = {int(a.attrib["id"]): a for a in app.find("actions")}
    if 26 not in actions or actions[26].tag != "hmiAction" or actions[26].attrib.get("target") != "15":
        fail("action 26 must be hmiAction target=15")

    models = {int(m.attrib["id"]): m for m in app.find("models")}
    if len(models) != len(app.find("models")):
        fail("duplicate model ids")
    if models.get(43) is None or models[43].tag != "textIdModel" or models[43].attrib.get("textId") != "40":
        fail("model 43 must be textIdModel textId=40")
    for mid in (44, 45, 46, 47):
        if models.get(mid) is None or models[mid].tag != "raDataModel":
            fail("model %d must be raDataModel" % mid)

    states = {int(s.attrib["id"]): s for s in app.find("hmiStates")}
    if len(states) != len(app.find("hmiStates")):
        fail("duplicate state ids")
    if 15 not in states:
        fail("state 15 missing")
    np = states[15]
    if np.attrib.get("parentId") != "10" or np.attrib.get("textModel") != "43":
        fail("state 15 must have parentId=10 and textModel=43")
    labels = np.findall("./components/label")
    if [l.attrib.get("model") for l in labels] != ["44", "45", "46", "47"]:
        fail("state 15 labels must use models 44..47")

    menu = states.get(10)
    if menu is None:
        fail("state 10 missing")
    button = None
    for c in menu.findall("./components/button"):
        if c.attrib.get("action") == "26":
            button = c
            break
    if button is None or button.attrib.get("model") != "43":
        fail("menu button action 26 model 43 missing")

    try:
        with zipfile.ZipFile(TEXTS_ZIP, "r") as zf:
            names = zf.namelist()
            for required in ("zh-CN.txt", "en-US.txt"):
                if required not in names:
                    fail("TextDB missing %s" % required)
            zh = zf.read("zh-CN.txt").decode("utf-8")
            en = zf.read("en-US.txt").decode("utf-8")
            if "40=正在播放" not in zh.splitlines():
                fail("zh-CN TextDB missing 40=正在播放")
            if "40=Now Playing" not in en.splitlines():
                fail("en-US TextDB missing 40=Now Playing")
            for name in names:
                if not name.endswith(".txt"):
                    continue
                lines = zf.read(name).decode("utf-8").splitlines()
                if not any(line.startswith("40=") for line in lines):
                    fail("TextDB %s missing text 40" % name)
    except zipfile.BadZipFile:
        fail("NbtCarlink_ALL_Texts.zip is not a valid zip")

    print("PASS: HMI Now Playing XML/TextDB wiring tests")


if __name__ == "__main__":
    main()
