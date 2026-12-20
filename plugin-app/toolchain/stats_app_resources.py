#!/usr/bin/env python3
"""Generate EntryNav2 RHMI resources for MiniStatsApp (manifest, XML, Texts.zip, Images.zip)."""
import argparse
from pathlib import Path
import sys
import xml.etree.ElementTree as ET
import zipfile

ROOT = Path(__file__).resolve().parents[1]

LANGS = {
    "de": "Deutsch",
    "en-UK": "English (UK)",
    "en-US": "English (US)",
    "es-ES": "Espanol",
    "es-US": "Espanol (US)",
    "fr-FR": "Francais",
    "fr-CA": "Francais (CA)",
    "it": "Italiano",
    "pt": "Portugues",
    "ru": "Russian",
    "pl": "Polski",
    "zh-CN": "Chinese (Simplified)",
    "zh-cn": "Chinese (Simplified)",
    "zh-TW": "Chinese (Traditional)",
}

IMAGE_FILES = {
    "58001.png": "row_icon_63x54.png",
    "58011.png": "tb_engine_63x54.png",
    "58012.png": "tb_fuel_63x54.png",
    "58013.png": "tb_ecu_63x54.png",
    "58014.png": "tb_clear_63x54.png",
    "58015.png": "tb_console_63x54.png",
}


def strings() -> dict:
    return {
        1: "MINI Stats",
        10: "1 Engine Core",
        11: "2 Fuel & Emissions",
        12: "3 Vehicle / 6 ECUs",
        13: "4 Clear & Control",
        14: "Console / Clear & Settings",
        15: "Scan all 6 ECUs now (19 02 AF)",
        16: "MOST polling (off for servicing/coding)",
        17: "Export snapshot to /tmp/mini_stats_last.txt",
        18: "Confirm DTC clear (14 FF FF FF)",
        19: "Cancel and return",
        21: "DTC clear: second confirmation",
        22: "Return to dashboard",
        23: "ECU fault details",
        24: "Refresh all DTCs (19 02 AF)",
        25: "Select next ECU",
    }


def node(parent, tag, **attrs):
    return ET.SubElement(parent, tag, {k: str(v) for k, v in attrs.items()})


def build_manifest() -> bytes:
    return (
        '<?xml version="1.0" encoding="utf-8"?>\n'
        "<plugin>\n"
        "\t<name>MiniStatsApp</name>\n"
        "\t<type>App</type>\n"
        "\t<file>{pluginDir}/MiniStatsApp</file>\n"
        "\t<config>\n"
        "\t\t<autoStart>yes</autoStart>\n"
        "\t\t<dependencies>\n"
        "\t\t\t<pluginAppConnector>\n"
        "\t\t\t\t<type>Etch</type>\n"
        "\t\t\t\t<id>214</id>\n"
        "\t\t\t\t<asyncCallbacks>yes</asyncCallbacks>\n"
        "\t\t\t</pluginAppConnector>\n"
        "\t\t</dependencies>\n"
        "\t\t<parameters>\n"
        "\t\t\t<DescFile>{pluginDir}/MiniStatsApp.xml</DescFile>\n"
        "\t\t\t<TextDBFile>{pluginDir}/MiniStatsApp_ALL_Texts.zip</TextDBFile>\n"
        "\t\t\t<ImageDBFile>{pluginDir}/MiniStatsApp_ALL_Images.zip</ImageDBFile>\n"
        "\t\t</parameters>\n"
        "\t</config>\n"
        "</plugin>\n"
    ).encode("utf-8")


def build_xml() -> bytes:
    txt = strings()
    root = ET.Element("pluginApps")
    app = node(
        root,
        "pluginApp",
        applicationType="OnlineServices",
        applicationWeight=220,
        entryButtonFocusID=32755,
        insertAfterFocusID=2270,
        insertStateID=20,
        text=txt[1],
    )
    node(app, "comment")
    node(
        node(app, "entryButton", action=100, id=1, model=400, imageModel=4, previewModel=22),
        "properties",
    )

    actions = node(app, "actions")
    # Reusable HMI state navigation actions (State 15 is intentionally excluded!)
    for aid, target in [(100, 10), (104, 14), (106, 16)]:
        node(actions, "hmiAction", id=aid, target=target)
    # Interactive RA actions (STRICT 1:1 binding per component/slot)
    ra_ids = [
        201,
        210, 211, 212, 213, 214,
        215, 216, 217,
        220, 221,
        231, 232, 233, 234,
        241, 242, 243, 244,
        251, 252, 253, 254,
    ]
    for aid in ra_ids:
        node(actions, "raAction", id=aid)

    models = node(app, "models")
    node(models, "imageIdModel", id=4, imageId=58001)
    node(models, "raPreviewModel", id=22, modelType="StatePreview", previewState=10)

    # Native left controlbar monochrome icon models (58011..58015)
    for mid, iid in [(51, 58011), (52, 58012), (53, 58013), (54, 58014), (55, 58015)]:
        node(models, "imageIdModel", id=mid, imageId=iid)

    # Single 1280x480 software-rendered canvas model (switches Pages 0..3 with zero state flicker)
    node(models, "raImageModel", id=109)

    # Boolean model for MOST polling checkbox
    node(models, "raBoolModel", id=301)

    # Static UTF-8 TextID models
    text_models = [
        (400, 1),
        (401, 10),
        (402, 11),
        (403, 12),
        (404, 13),
        (405, 14),
        (406, 15),
        (407, 16),
        (408, 17),
        (409, 18),
        (410, 19),
        (412, 21),
        (413, 22),
        (414, 23),
        (415, 24),
        (416, 25),
    ]
    for mid, tid in text_models:
        node(node(models, "textIdModel", id=mid, textId=tid), "synonyms")

    # Dynamic UTF-16 data models (Control, Confirm, and DTC Detail states)
    for mid in [501, 502, 503, 504, 505, 506, 507, 508]:
        node(models, "raDataModel", id=mid)

    # Native HeaderAndDetail 2-row 3-text card list (Rule #74: LT_Button_A4A_2Row_3Text_CurDyn, no speedlock)
    node(models, "raListModel", id=550, modelType="HeaderAndDetail")

    events = node(app, "events")
    for eid, target in [(90, 10), (94, 14), (95, 15), (96, 16)]:
        node(events, "focusEvent", id=eid, target=target)

    states = node(app, "hmiStates")

    # State 10: Native MINI left curved icon rail (<toolbarHmiState>) + 1280x480 single canvas
    # Rotating the iDrive wheel highlights buttons 860..863 and fires selectAction 231..234
    # immediately via UICOMPONENT_FOCUSED; button 864 opens State 14 on press (no selectAction).
    st_main = node(states, "toolbarHmiState", id=10, text=txt[1], textModel=400)
    opt_main = node(st_main, "optionComponents")
    node(opt_main, "button", action=251, id=800, model=401, text=txt[10])
    node(opt_main, "button", action=252, id=801, model=402, text=txt[11])
    node(opt_main, "button", action=253, id=802, model=403, text=txt[12])
    node(opt_main, "button", action=254, id=803, model=404, text=txt[13])
    node(opt_main, "button", action=104, id=804, model=405, text=txt[14])
    node(opt_main, "button", action=201, id=805, model=406, text=txt[15])
    node(opt_main, "button", action=106, id=806, model=414, text=txt[23])

    tb = node(st_main, "toolbarComponents")
    node(tb, "button", id=860, imageModel=51, tooltipModel=401, selectAction=231, action=241)
    node(tb, "button", id=861, imageModel=52, tooltipModel=402, selectAction=232, action=242)
    node(tb, "button", id=862, imageModel=53, tooltipModel=403, selectAction=233, action=243)
    node(tb, "button", id=863, imageModel=54, tooltipModel=404, selectAction=234, action=244)
    node(tb, "button", id=864, imageModel=55, tooltipModel=405, action=104)

    comp = node(st_main, "components")
    img = node(comp, "image", id=309, model=109)
    props = node(img, "properties")
    for key, value in [(2, "false"), (3, "true"), (9, 1280), (10, 480), (20, 0), (21, 0)]:
        node(props, "property", id=key, value=value)

    # State 14: Native RHMI Knob-Driven Control Console
    st_ctrl = node(states, "hmiState", id=14, parentId=10, text=txt[14], textModel=405)
    opt_ctrl = node(st_ctrl, "optionComponents")
    node(opt_ctrl, "button", action=100, id=840, model=413, text=txt[22])

    c_ctrl = node(st_ctrl, "components")
    node(c_ctrl, "label", id=601, model=503, text="Interlock")
    node(c_ctrl, "label", id=602, model=504, text="Receipt")
    node(c_ctrl, "separator", id=603)
    node(c_ctrl, "button", action=210, id=604, model=406, text=txt[15])
    node(c_ctrl, "button", action=211, id=605, model=501, text="Target ECU")
    node(c_ctrl, "button", action=106, id=612, model=507, text="DTC Detail")
    node(c_ctrl, "button", action=212, id=606, model=502, text="Clear DTC")
    node(c_ctrl, "separator", id=607)
    node(c_ctrl, "checkbox", action=213, id=608, model=301, text=txt[16], textModel=407)
    node(c_ctrl, "button", action=214, id=609, model=408, text=txt[17])

    # State 15: Two-Step Clear-DTC Confirmation Screen (only entered via focusEvent 95)
    st_conf = node(states, "hmiState", id=15, parentId=14, text=txt[21], textModel=412)
    c_conf = node(st_conf, "components")
    node(c_conf, "label", id=701, model=505, text="Confirm")
    node(c_conf, "label", id=702, model=506, text="Requirement")
    node(c_conf, "separator", id=703)
    node(c_conf, "button", action=220, id=704, model=409, text=txt[18])
    node(c_conf, "button", action=221, id=705, model=410, text=txt[19])

    # State 16: Native Scrollable HeaderAndDetail DTC Card List
    # (No action on <list> so clicking an item is a safe no-op; iDrive rotary wheel scrolls natively.)
    st_dtc = node(states, "hmiState", id=16, parentId=14, text=txt[23], textModel=414)
    opt_dtc = node(st_dtc, "optionComponents")
    node(opt_dtc, "button", action=216, id=850, model=415, text=txt[24])
    node(opt_dtc, "button", action=217, id=851, model=416, text=txt[25])
    node(opt_dtc, "button", action=100, id=852, model=413, text=txt[22])

    c_dtc = node(st_dtc, "components")
    node(c_dtc, "button", action=215, id=751, model=508, text="Clear Module DTC")
    node(c_dtc, "separator", id=752)
    node(c_dtc, "list", id=753, model=550)

    ET.indent(root, space="  ")
    return ET.tostring(root, encoding="utf-8", xml_declaration=True) + b"\n"


def write_zip(path: Path, members: dict) -> None:
    with zipfile.ZipFile(path, "w") as z:
        for name in sorted(members.keys()):
            info = zipfile.ZipInfo(name)
            info.create_system = 3
            info.external_attr = 0o100644 << 16
            z.writestr(info, members[name], compress_type=zipfile.ZIP_DEFLATED)


def generate(out_dir: Path) -> None:
    out_dir.mkdir(parents=True, exist_ok=True)
    img_members = {}
    for zip_name, src_name in IMAGE_FILES.items():
        icon_path = ROOT / "res" / src_name
        if not icon_path.exists():
            raise FileNotFoundError(f"missing icon {icon_path}; run res/make_icon.py first")
        img_members[zip_name] = icon_path.read_bytes()

    (out_dir / "MiniStatsApp.manifest").write_bytes(build_manifest())
    (out_dir / "MiniStatsApp.xml").write_bytes(build_xml())
    write_zip(out_dir / "MiniStatsApp_ALL_Images.zip", img_members)

    base_strings = strings()
    text_files = {}
    for lang, name in LANGS.items():
        rows = {100000: name, **base_strings}
        text_files[f"{lang}.txt"] = "".join(f"{k}={v}\n" for k, v in sorted(rows.items())).encode("utf-8")
    write_zip(out_dir / "MiniStatsApp_ALL_Texts.zip", text_files)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("output", type=Path)
    generate(parser.parse_args().output)
