#!/usr/bin/env python3
"""Generate the panel device model (rooms / devices / fields / KNX group object
bindings) from the ETS application definition KNX_Smart_Panel_720.xml.

The XML is the OpenKNXproducer project of the ETS application program: it
defines the parameter memory layout, the static and module based communication
objects (KO) and how the modules of the panel (KNX channels, function pages,
scene groups, logic functions, HVAC controller, weekly timer, voice reminder,
inputs, ...) are instantiated from parameters.

This tool evaluates the XML with its default parameter values (the values ETS
starts with when the product is added to a project) and writes the resulting
device model as C tables:

    components/device_model/device_model_xml.c          rooms / devices / fields
    components/device_model/include/device_model_xml.h  table declarations

Every field carries the absolute KNX group object number (KO) and DPT plus a
command object and an optional status/feedback object, so the firmware binds
its fields to the communication objects defined by the ETS application. Where
KNX_Smart_Panel_720.h defines a name for a KO number, the C tables use that
KoXxx macro (see tools/make_knxprod.py) instead of the bare number.

The generated tables only hold what the ETS application header does not export:
the XML default devices, the panel objects and the layout of the repeated Page
/ KNX Channel module instances. All single occurrence parameters (home page
items, navigation functions, page / channel counts, ...) are read at runtime
through the macros of knxprod.h; the XML defaults of those parameters are
emitted as the default parameter image dm_xml_param_defaults, used while the
device has not been programmed by ETS.

Usage:
    python tools/gen_device_model.py --dump    # print the evaluated model
    python tools/gen_device_model.py           # (re)generate the C tables
    python tools/gen_device_model.py --json model.json
"""
from __future__ import annotations

import argparse
import hashlib
import json
import re
import sys
import xml.etree.ElementTree as ET
from collections import OrderedDict
from pathlib import Path

NS = "{http://knx.org/xml/project/20}"

# "General" / "Extension function" objects are panel functions (date, time,
# screen, proximity, ...), not user devices.
PANEL_SYSTEM_GROUPS = {"General", "Extension function"}

# Panel level objects (dm_system_t in device_model.h), keyed by the normalised
# English object / function name.
SYSTEM_IDS = {
    "inoperation": "DM_SYS_IN_OPERATION",
    "date": "DM_SYS_DATE",
    "time": "DM_SYS_TIME",
    "screenbrightness": "DM_SYS_SCREEN_BRIGHTNESS",
    "screenlocking": "DM_SYS_SCREEN_LOCK",
    "screenon/off": "DM_SYS_SCREEN_ON",
    "nightmode": "DM_SYS_NIGHT_MODE",
    "summertimestatus": "DM_SYS_SUMMER_TIME",
    "dis/enproximityfunction": "DM_SYS_PROXIMITY_ENABLE",
    "proximityinput": "DM_SYS_PROXIMITY_INPUT",
    "proximityoutput": "DM_SYS_PROXIMITY_OUTPUT",
    "mainscenetrigger": "DM_SYS_MAIN_SCENE",
}

# KNX channel function (PT-F_Function enumeration value) -> device kind
CHANNEL_FUNCTION_KIND = {
    1: "DM_KIND_LIGHT",
    2: "DM_KIND_LIGHT",
    3: "DM_KIND_DIMMER",
    4: "DM_KIND_DIMMER",
    5: "DM_KIND_DIMMER",
    6: "DM_KIND_DIMMER",
    7: "DM_KIND_DIMMER",
    8: "DM_KIND_DIMMER",
    9: "DM_KIND_DIMMER",
    10: "DM_KIND_CURTAIN",
    11: "DM_KIND_CURTAIN",
    12: "DM_KIND_CURTAIN",
    13: "DM_KIND_CURTAIN",
    14: "DM_KIND_CURTAIN",
    16: "DM_KIND_AIR_CONDITIONER",
    22: "DM_KIND_FLOOR_HEATING",
    24: "DM_KIND_AIR_CONDITIONER",
    25: "DM_KIND_SCENE_PANEL",
    26: "DM_KIND_SCENE_PANEL",
    27: "DM_KIND_SCENE_PANEL",
    28: "DM_KIND_SCENE_PANEL",
    29: "DM_KIND_SCENE_PANEL",
    30: "DM_KIND_SOCKET",
    31: "DM_KIND_SOCKET",
    32: "DM_KIND_SOCKET",
    33: "DM_KIND_SENSOR",
    34: "DM_KIND_SENSOR",
    35: "DM_KIND_SENSOR",
    36: "DM_KIND_SENSOR",
    37: "DM_KIND_SENSOR",
    38: "DM_KIND_SENSOR",
    39: "DM_KIND_SENSOR",
    40: "DM_KIND_SENSOR",
    41: "DM_KIND_SENSOR",
    42: "DM_KIND_SENSOR",
    43: "DM_KIND_SENSOR",
    44: "DM_KIND_SENSOR",
    45: "DM_KIND_SCENE_PANEL",
}

KIND_ICON = {
    "DM_KIND_LIGHT": "light",
    "DM_KIND_DIMMER": "light",
    "DM_KIND_AIR_CONDITIONER": "ac",
    "DM_KIND_CURTAIN": "curtain",
    "DM_KIND_SCENE_PANEL": "scene",
    "DM_KIND_SENSOR": "sensor",
    "DM_KIND_FLOOR_HEATING": "heating",
    "DM_KIND_SOCKET": "socket",
}

# Fallback display glyph per device kind (used when the XML icon name has no
# usable CJK character, e.g. "PM2.5").
KIND_GLYPH = {
    "DM_KIND_LIGHT": "灯",
    "DM_KIND_DIMMER": "灯",
    "DM_KIND_AIR_CONDITIONER": "空",
    "DM_KIND_CURTAIN": "帘",
    "DM_KIND_SCENE_PANEL": "场",
    "DM_KIND_SENSOR": "感",
    "DM_KIND_FLOOR_HEATING": "暖",
    "DM_KIND_SOCKET": "电",
}


def glyph_from_text(text: str, fallback: str) -> str:
    """First CJK character of an XML icon name (e.g. "吸顶灯" -> "灯")."""
    text = (text or "").strip()
    if not text or text.startswith("通用"):
        return fallback
    for ch in text:
        if 0x4E00 <= ord(ch) <= 0x9FFF:
            return ch
    return fallback

KIND_BY_FIELD = {
    "DM_FIELD_TARGET_TEMP": "DM_KIND_FLOOR_HEATING",
    "DM_FIELD_POSITION": "DM_KIND_CURTAIN",
    "DM_FIELD_LEVEL": "DM_KIND_DIMMER",
    "DM_FIELD_SCENE": "DM_KIND_SCENE_PANEL",
    "DM_FIELD_COLOR": "DM_KIND_DIMMER",
    "DM_FIELD_CURRENT_TEMP": "DM_KIND_SENSOR",
    "DM_FIELD_HUMIDITY": "DM_KIND_SENSOR",
    "DM_FIELD_PM25": "DM_KIND_SENSOR",
    "DM_FIELD_CO2": "DM_KIND_SENSOR",
    "DM_FIELD_POWER": "DM_KIND_LIGHT",
    "DM_FIELD_LOCK": "DM_KIND_LIGHT",
}

# (regex over normalised English name/function, DPT main filter or None, field type)
FIELD_RULES = [
    (r"locking", None, "DM_FIELD_LOCK"),
    (r"switch,?status|status,?switch|switchingstate", 1, "DM_FIELD_POWER"),
    (r"^(switch|press/releaseswitch|poweron/off)$", 1, "DM_FIELD_POWER"),
    (r"brightness,?status|brightnessstatus", 5, "DM_FIELD_LEVEL"),
    (r"brightnessdimming|brightnessvalue|brightnesscontrolvalue", 5, "DM_FIELD_LEVEL"),
    (r"curtainposition,?status|blindposition,?status", 5, "DM_FIELD_POSITION"),
    (r"curtainposition|blindposition|slatposition", 5, "DM_FIELD_POSITION"),
    (r"setpoint.*status|status.*setpoint", 9, "DM_FIELD_TARGET_TEMP"),
    (r"setpoint|targettemperature", 9, "DM_FIELD_TARGET_TEMP"),
    (r"humidity", 9, "DM_FIELD_HUMIDITY"),
    (r"pm2\.?5", 9, "DM_FIELD_PM25"),
    (r"co2", 9, "DM_FIELD_CO2"),
    (r"temperature", 9, "DM_FIELD_CURRENT_TEMP"),
    (r"operationmode|controlmode", 20, "DM_FIELD_MODE"),
    (r"fanspeed", 5, "DM_FIELD_FAN"),
    (r"scene", 17, "DM_FIELD_SCENE"),
    (r"scene", 18, "DM_FIELD_SCENE"),
    (r"rgbw|rgb", 232, "DM_FIELD_COLOR"),
    (r"rgbw|rgb", 251, "DM_FIELD_COLOR"),
]

FEEDBACK_ZH = re.compile(r"(状态接收|状态反馈|反馈)")
FEEDBACK_EN = re.compile(r"(status|feedback)")


def tag(elem: ET.Element) -> str:
    return elem.tag.split("}")[-1]


def short_id(value: str | None) -> str:
    if not value:
        return value or ""
    return value.rsplit("_", 1)[-1]


def dpt_text(raw: str | None) -> str:
    """DPST-1-1 -> 1.001; other spellings are kept unchanged."""
    if not raw:
        return ""
    m = re.match(r"^DPST-(\d+)-(\d+)$", raw)
    if m:
        return f"{int(m.group(1))}.{int(m.group(2)):03d}"
    return raw


def norm(text: str | None) -> str:
    return re.sub(r"[\s_]+", "", (text or "").lower())


def truncate_utf8(text: str, max_bytes: int) -> str:
    data = text.encode("utf-8")
    if len(data) <= max_bytes:
        return text
    return data[:max_bytes].decode("utf-8", "ignore")


class Bind:
    """One resolved communication object of the evaluated configuration."""

    def __init__(self):
        self.ko = 0
        self.dpt = ""
        self.name_en = ""
        self.function_en = ""
        self.name_zh = ""
        self.function_zh = ""
        self.text = ""
        self.size = ""
        self.group = ""
        self.owner = ""
        self.module_id = ""
        self.index = 0
        self.block = ""
        self.args: dict = {}
        self.module_params: dict = {}
        self.flags: dict = {}

    def as_dict(self):
        return {
            "ko": self.ko,
            "dpt": self.dpt,
            "name": self.name_en,
            "function": self.function_en,
            "name_zh": self.name_zh,
            "function_zh": self.function_zh,
            "text": self.text,
            "size": self.size,
            "group": self.group,
            "owner": self.owner,
            "module": short_id(self.module_id),
            "index": self.index,
            "flags": self.flags,
        }


class XmlModel:
    """Indexes the application program XML and evaluates its default config."""

    def __init__(self, path: Path):
        self.path = path
        self.sha256 = hashlib.sha256(path.read_bytes()).hexdigest()
        root = ET.parse(path).getroot()
        self.app = root.find(
            f"{NS}ManufacturerData/{NS}Manufacturer/{NS}ApplicationPrograms/{NS}ApplicationProgram"
        )
        if self.app is None:
            raise SystemExit(f"{path}: ApplicationProgram not found")
        self.app_id = self.app.get("Id")
        self.app_version = int(self.app.get("ApplicationVersion") or 0)
        self.prefix = f"{self.app_id}_"

        self.param_types: dict[str, dict] = {}
        self.params: dict[str, dict] = {}
        self.param_refs: dict[str, dict] = {}
        self.com_objects: dict[str, dict] = {}
        self.com_object_refs: dict[str, dict] = {}
        self.allocators: dict[str, dict] = {}
        self.module_defs: dict[str, dict] = {}
        self.module_dynamic: dict[str, ET.Element] = {}
        self.module_param_names: dict[str, dict[str, str]] = {}
        self.translations: dict[str, dict[str, str]] = {}
        self._param_names: dict[str, str] = {}

        self._index_translations(root)
        self._index_children(self.app.find(f"{NS}Static"))
        for md in self.app.find(f"{NS}ModuleDefs") or []:
            self._index_module(md)
        self.dynamic = self.app.find(f"{NS}Dynamic")

        self.binds: list[Bind] = []
        self.module_instances: list[dict] = []
        self.warnings: list[str] = []

    # ------------------------------------------------------------------ index

    def _index_translations(self, root: ET.Element) -> None:
        for lang in root.iter(f"{NS}Language"):
            for tu in lang.iter(f"{NS}TranslationUnit"):
                for te in tu:
                    ref = te.get("RefId")
                    for tr in te:
                        name = tr.get("AttributeName") or ""
                        text = tr.get("Text")
                        if ref and name and text:
                            self.translations.setdefault(ref, {})[name] = text

    def translate(self, elem_id: str | None, attribute: str, fallback: str | None = None) -> str:
        if elem_id:
            table = self.translations.get(elem_id)
            if table and table.get(attribute):
                return table[attribute]
        return fallback or ""

    def _index_children(self, container: ET.Element | None) -> None:
        if container is None:
            return
        for child in container:
            name = tag(child)
            if name == "ParameterTypes":
                for pt in child:
                    self._index_param_type(pt)
            elif name == "Parameters":
                for p in child.iter(f"{NS}Parameter"):
                    mem = p.find(f"{NS}Memory")
                    offset = mem.get("Offset") if mem is not None else None
                    self.params[p.get("Id")] = {
                        "name": p.get("Name"),
                        "type": p.get("ParameterType"),
                        "value": p.get("Value"),
                        "text": p.get("Text"),
                        "mem_offset": int(offset) if offset is not None else None,
                        "mem_bit": int(mem.get("BitOffset") or 0) if mem is not None else 0,
                        "bits": int((self.param_types.get(p.get("ParameterType") or "") or {}).get("bits") or 0),
                    }
                    self._param_names.setdefault(p.get("Name") or "", p.get("Id"))
                # Parameters inside a <Union> share the memory of the union.
                for un in child.iter(f"{NS}Union"):
                    mem = un.find(f"{NS}Memory")
                    if mem is None or mem.get("Offset") is None:
                        continue
                    base_offset = int(mem.get("Offset"))
                    for up in un.findall(f"{NS}Parameter"):
                        entry = self.params.get(up.get("Id"))
                        if entry is not None and entry.get("mem_offset") is None:
                            entry["mem_offset"] = base_offset + int(up.get("Offset") or 0)
                            entry["mem_bit"] = int(up.get("BitOffset") or 0)
            elif name == "ParameterRefs":
                for pr in child:
                    if tag(pr) != "ParameterRef":
                        continue
                    self.param_refs[pr.get("Id")] = {
                        "ref": pr.get("RefId"),
                        "value": pr.get("Value"),
                        "name": pr.get("Name"),
                        "text": pr.get("Text"),
                    }
            elif name in ("ComObjectTable", "ComObjects"):
                for co in child:
                    if tag(co) == "ComObject":
                        self.com_objects[co.get("Id")] = self._obj_dict(co)
            elif name == "ComObjectRefs":
                for cr in child:
                    if tag(cr) == "ComObjectRef":
                        self.com_object_refs[cr.get("Id")] = self._ref_dict(cr)
            elif name == "Allocators":
                for al in child:
                    self.allocators[al.get("Id")] = {
                        "name": al.get("Name"),
                        "start": int(al.get("Start") or 0),
                        "max": int(al.get("maxInclusive") or 0),
                        "next": int(al.get("Start") or 0),
                    }

    @staticmethod
    def _obj_dict(co: ET.Element) -> dict:
        return {
            "id": co.get("Id"),
            "number": int(co.get("Number") or 0),
            "base": co.get("BaseNumber"),
            "name": co.get("Name"),
            "text": co.get("Text"),
            "function": co.get("FunctionText"),
            "size": co.get("ObjectSize"),
            "read": co.get("ReadFlag"),
            "write": co.get("WriteFlag"),
            "transmit": co.get("TransmitFlag"),
            "update": co.get("UpdateFlag"),
        }

    @staticmethod
    def _ref_dict(cr: ET.Element) -> dict:
        return {
            "id": cr.get("Id"),
            "ref": cr.get("RefId"),
            "name": cr.get("Name"),
            "text": cr.get("Text"),
            "function": cr.get("FunctionText"),
            "dpt": cr.get("DatapointType"),
            "read": cr.get("ReadFlag"),
            "write": cr.get("WriteFlag"),
            "transmit": cr.get("TransmitFlag"),
            "update": cr.get("UpdateFlag"),
        }

    def enum_text(self, param_id: str | None, value: object) -> str:
        """Chinese (or English) text of a parameter enumeration value."""
        if not param_id:
            return ""
        param = self.params.get(param_id) or {}
        ptype = self.param_types.get(param.get("type") or "") or {}
        entry = (ptype.get("enums") or {}).get(str(value)) or {}
        return entry.get("zh") or entry.get("text") or ""

    def param_named(self, name: str) -> tuple[str, dict] | tuple[None, None]:
        """Finds a parameter by its Name attribute (first match)."""
        if name in self._param_names:
            pid = self._param_names[name]
            return pid, self.params[pid]
        return None, None

    def _index_param_type(self, pt: ET.Element) -> None:
        kind = tag(list(pt)[0]) if len(pt) else "TypeUnknown"
        first = list(pt)[0] if len(pt) else None
        info = {
            "name": pt.get("Name"),
            "kind": kind,
            "bits": int(first.get("SizeInBit") or 0) if first is not None else 0,
            "enums": {},
        }
        for en in pt.iter():
            if tag(en) == "Enumeration":
                info["enums"][en.get("Value")] = {
                    "text": en.get("Text"),
                    "zh": self.translate(en.get("Id"), "Text", en.get("Text")),
                }
        self.param_types[pt.get("Id")] = info

    def _index_module(self, md: ET.Element) -> None:
        args = {}
        for ar in md.find(f"{NS}Arguments") or []:
            if tag(ar) != "Argument":
                continue
            args[ar.get("Id")] = {
                "name": ar.get("Name"),
                "allocates": int(ar.get("Allocates") or 0),
                "type": ar.get("Type") or "Numeric",
            }
        self.module_defs[md.get("Id")] = {
            "name": md.get("Name"),
            "args": args,
            "zh": self.translate(md.get("Id"), "Name", md.get("Name")),
        }
        static = md.find(f"{NS}Static")
        if static is not None:
            self._index_children(static)
            names = {}
            for p in static.iter(f"{NS}Parameter"):
                names.setdefault(p.get("Name"), p.get("Id"))
            self.module_param_names[md.get("Id")] = names
        dyn = md.find(f"{NS}Dynamic")
        if dyn is not None:
            self.module_dynamic[md.get("Id")] = dyn

    # ------------------------------------------------------------- evaluation

    def value_of(self, ref_id: str | None, scope: dict) -> str | None:
        if not ref_id:
            return None
        if ref_id in scope:
            return scope[ref_id]
        ref = self.param_refs.get(ref_id)
        if ref is not None:
            if ref["value"] is not None:
                return ref["value"]
            return self.value_of(ref["ref"], scope)
        par = self.params.get(ref_id)
        if par is not None:
            return par["value"]
        return None

    def numeric(self, ref_id: str | None, scope: dict, default: int = 0) -> int:
        raw = self.value_of(ref_id, scope)
        if raw is None:
            return default
        try:
            return int(str(raw).strip())
        except ValueError:
            return default

    @staticmethod
    def when_matches(test: str, value: str | None) -> bool:
        if value is None:
            value = "0"
        test = (test or "").strip()
        if not test:
            return True
        m = re.match(r"^(==|=|<=|>=|<|>)?\s*(.+)$", test)
        if not m:
            return False
        op = m.group(1) or "="
        rhs = m.group(2).strip()
        try:
            left, right = int(str(value).strip()), int(rhs)
        except ValueError:
            left, right = str(value).strip(), rhs
        if op in ("=", "=="):
            return left == right
        if op == "<":
            return left < right
        if op == "<=":
            return left <= right
        if op == ">":
            return left > right
        if op == ">=":
            return left >= right
        return False

    def _allocate(self, allocator_id: str, size: int) -> int:
        al = self.allocators.get(allocator_id)
        if al is None:
            raise SystemExit(f"unknown allocator {allocator_id}")
        value = al["next"]
        al["next"] = value + max(size, 1)
        return value

    def evaluate(self) -> None:
        self.binds.clear()
        self.module_instances.clear()
        self.warnings.clear()
        for al in self.allocators.values():
            al["next"] = al["start"]
        ctx = {"group": "", "owner": "", "module_id": "", "index": 0, "args": {}, "params": {}, "block": ""}
        self._walk(self.dynamic, {}, ctx)

    def _walk(self, elem: ET.Element, scope: dict, ctx: dict) -> None:
        for child in elem:
            self._walk_node(child, scope, ctx)

    def _walk_node(self, node: ET.Element, scope: dict, ctx: dict) -> None:
        name = tag(node)
        if name == "ParameterRefRef":
            val = node.get("Value")
            if val is not None:
                scope = dict(scope)
                scope[node.get("RefId")] = val
            return
        if name == "choose":
            value = self.value_of(node.get("ParamRefId"), scope)
            for when in node:
                if tag(when) == "when" and self.when_matches(when.get("test"), value):
                    self._walk(when, scope, ctx)
            return
        if name == "Channel":
            ctx = dict(ctx)
            ctx["group"] = node.get("Name") or node.get("Text") or ctx.get("group", "")
            self._walk(node, scope, ctx)
            return
        if name == "ParameterBlock":
            ctx = dict(ctx)
            ctx["block"] = node.get("Name") or ctx.get("block", "")
            self._walk(node, scope, ctx)
            return
        if name == "Repeat":
            count = self.numeric(node.get("ParameterRefId"), scope, 0)
            for i in range(max(0, min(count, 200))):
                sub = dict(ctx)
                sub["index"] = i + 1
                self._walk(node, scope, sub)
            return
        if name == "Module":
            self._walk_module(node, scope, ctx)
            return
        if name == "ComObjectRefRef":
            self._collect_object(node, scope, ctx)
            return
        self._walk(node, scope, ctx)

    def _walk_module(self, node: ET.Element, scope: dict, ctx: dict) -> None:
        md_id = node.get("RefId")
        md = self.module_defs.get(md_id)
        if md is None:
            return
        args: dict = {}
        for arg in node:
            kind = tag(arg)
            if kind not in ("NumericArg", "TextArg"):
                continue
            arg_def = md["args"].get(arg.get("RefId"))
            if arg_def is None:
                continue
            if kind == "NumericArg":
                if arg.get("Value") is not None:
                    value = int(arg.get("Value"))
                elif arg.get("AllocatorRefId"):
                    value = self._allocate(arg.get("AllocatorRefId"), arg_def["allocates"])
                else:
                    value = 0
            else:
                value = arg.get("Value") if arg.get("Value") is not None else arg.get("Text") or ""
            args[arg.get("RefId")] = value
            args[arg_def["name"]] = value

        params = {}
        for pname, pid in (self.module_param_names.get(md_id) or {}).items():
            params[pname] = (self.params.get(pid) or {}).get("value")

        sub = dict(ctx)
        sub["owner"] = md["name"]
        sub["module_id"] = md_id
        sub["args"] = args
        sub["params"] = params

        self.module_instances.append(
            {
                "module": md["name"],
                "instance": node.get("Name"),
                "index": ctx.get("index", 0),
                "block": ctx.get("block", ""),
                "group": ctx.get("group", ""),
                "args": {k: v for k, v in args.items() if not k.startswith("M-00FA")},
                "params": {k: v for k, v in params.items() if v not in (None, "")},
            }
        )

        dyn = self.module_dynamic.get(md_id)
        if dyn is not None:
            inst_scope = dict(scope)
            inst_scope.update(args)
            self._walk(dyn, inst_scope, sub)

    def _collect_object(self, node: ET.Element, scope: dict, ctx: dict) -> None:
        ref_id = node.get("RefId")
        cr = self.com_object_refs.get(ref_id)
        if cr is None:
            return
        co = self.com_objects.get(cr["ref"])
        if co is None:
            return
        base = 0
        if co["base"]:
            arg_value = ctx["args"].get(co["base"], scope.get(co["base"], 0))
            base = int(arg_value or 0)
        ko = base + int(co["number"])
        if ko <= 0:
            return

        bind = Bind()
        bind.ko = ko
        bind.dpt = dpt_text(cr["dpt"])
        bind.name_en = cr["name"] or co["name"] or ""
        bind.function_en = cr["function"] or co["function"] or ""
        bind.name_zh = self.translate(ref_id, "Name", "") or self.translate(co["id"], "Name", "")
        bind.function_zh = self.translate(ref_id, "FunctionText", "") or self.translate(
            co["id"], "FunctionText", ""
        )
        bind.text = self.translate(ref_id, "Text", "") or self.translate(
            co["id"], "Text", cr["text"] or co["text"] or ""
        )
        bind.size = co["size"] or ""
        bind.group = ctx.get("group", "")
        bind.owner = ctx.get("owner", "")
        bind.module_id = ctx.get("module_id", "")
        bind.index = int(ctx.get("index", 0))
        bind.block = ctx.get("block", "")
        bind.args = dict(ctx.get("args", {}))
        bind.module_params = dict(ctx.get("params", {}))
        bind.flags = {
            "read": cr["read"] or co["read"],
            "write": cr["write"] or co["write"],
            "transmit": cr["transmit"] or co["transmit"],
            "update": cr["update"] or co["update"],
        }
        self.binds.append(bind)


# ---------------------------------------------------------------- model build


def classify_field(bind: Bind):
    """Returns (dm_field_type or None, is_feedback)."""
    names = norm(bind.name_en)
    funcs = norm(bind.function_en)
    dpt_main = None
    if bind.dpt and "." in bind.dpt:
        try:
            dpt_main = int(bind.dpt.split(".")[0])
        except ValueError:
            dpt_main = None
    feedback = bool(FEEDBACK_EN.search(names)) or bool(FEEDBACK_ZH.search(bind.function_zh or ""))
    for pattern, dpt_filter, field in FIELD_RULES:
        rx = re.compile(pattern)
        if dpt_filter is not None and dpt_main is not None and dpt_main != dpt_filter:
            continue
        if rx.search(names) or rx.search(funcs):
            return field, feedback
    return None, feedback


def build_pages(model: XmlModel) -> tuple[list[dict], dict[int, int]]:
    """Function pages (Page module instances) as configured in the XML.

    Page module parameters (MD-8): Assign_Function_page_number, Description,
    Display_mode_of_function_page (0 = single function, 1 = multiple
    functions), Show_in_bottom_menu (0 = page is not listed in the bottom
    navigation bar and is opened as a sub-page with a back button),
    Number_of_function_icons_Max_6, Icon_1..Icon_6 (1..80 = KNX channel,
    81..95 = linked function page) and Function_4 (the channel shown in single
    function mode; shares its byte with Icon_1).
    """
    pages: list[dict] = []
    page_channel_map: dict[int, int] = {}
    page_instances = [mi for mi in model.module_instances if mi["module"] == "Page"]
    for n, mi in enumerate(page_instances):
        params = mi["params"]

        def num(key: str, default: int = 0) -> int:
            try:
                return int(params.get(key) or default)
            except (TypeError, ValueError):
                return default

        number = num("Assign_Function_page_number", n + 1) or (n + 1)
        name = (params.get("Description_max_18_char") or "").strip() or f"页面 {number}"
        mode = num("Display_mode_of_function_page", 0)
        slots = max(0, min(num("Number_of_function_icons_Max_6", 0), 6))
        icons: list[int] = []
        single_channel = 0
        if mode == 1:
            for idx in range(slots):
                value = num(f"Icon_{idx + 1}", 0)
                icons.append(value if 1 <= value <= 95 else 0)
        else:
            value = max(0, min(num("Function_4", 0), 80))
            single_channel = value
            icons = [0] * slots
        pages.append(
            {
                "number": number,
                "name": name,
                "display_mode": mode,
                "single_channel": single_channel,
                "icon_slots": slots,
                "icons": icons,
                "show_in_menu": num("Show_in_bottom_menu", 1) != 0,
            }
        )
        index = len(pages) - 1
        if mode == 0 and single_channel > 0:
            page_channel_map.setdefault(single_channel, index)
        for value in icons:
            if 1 <= value <= 80:
                page_channel_map.setdefault(value, index)
    return pages, page_channel_map


# HP_IconDisplay enumeration of the XML "Home page" items -> model field type
HOME_ITEM_FIELDS = {
    1: ("DM_FIELD_CURRENT_TEMP", "internal"),
    2: ("DM_FIELD_HUMIDITY", "internal"),
    3: ("DM_FIELD_CURRENT_TEMP", "external"),
    4: ("DM_FIELD_HUMIDITY", "external"),
    5: ("DM_FIELD_PM25", ""),
    8: ("DM_FIELD_CO2", ""),
}

HOME_ITEM_UNITS = {
    2: "%",
    4: "%",
    5: "μg/m³",
    6: "μg/m³",
    8: "ppm",
    10: "lx",
}


def build_home_items(model: XmlModel) -> list[dict]:
    """Home page environment items (Home page parameter block, CH-49).

    Item 1 uses P-7 Display_function (default 1 = 内部温度), Item 2 uses P-177
    Display_function_2 (default 2 = 内部湿度). The *_2 parameters belong to the
    second item.
    """
    specs = [
        {"func": "Display_function", "desc": "Function_description_max_18char",
         "unit": "Text_for_unit", "tunit": "Temperature_display_units_2"},
        {"func": "Display_function_2", "desc": "Function_description_max_18char_2",
         "unit": "Text_for_unit_2", "tunit": "Temperature_display_units_3"},
    ]
    items: list[dict] = []
    for spec in specs:
        pid, param = model.param_named(spec["func"])
        if param is None:
            continue
        try:
            kind = int(param.get("value") or 0)
        except (TypeError, ValueError):
            kind = 0
        if kind <= 0:
            continue
        enum_text = model.enum_text(pid, kind)
        _, desc_param = model.param_named(spec["desc"])
        name = ((desc_param or {}).get("value") or "").strip() or enum_text or f"项目 {kind}"
        unit = HOME_ITEM_UNITS.get(kind, "")
        if kind in (1, 3):
            _, unit_param = model.param_named(spec["unit"])
            _, tunit_param = model.param_named(spec["tunit"])
            try:
                fahrenheit = int((tunit_param or {}).get("value") or 0) == 1
            except ValueError:
                fahrenheit = False
            unit = "°F" if fahrenheit else ((unit_param or {}).get("value") or "°C")
        items.append(
            {
                "kind": kind,
                "name": truncate_utf8(name, 23),
                "unit": truncate_utf8(unit, 7),
                "enum": enum_text,
            }
        )
    return items


def build_ets_layout(model: XmlModel) -> dict:
    """Addresses of the ETS parameter memory the UI reads at runtime.

    They are the same values as the macros of KNX_Smart_Panel_720.h (fixed
    parameters) plus the module instance bases of the Page / KNX Channel
    modules (base + stride * (index - 1)) and the parameter offsets inside
    those module definitions.
    """
    layout: dict = {}

    def addr(name: str):
        _, param = model.param_named(name)
        return (param or {}).get("mem_offset")

    layout["display_function"] = addr("Display_function")
    layout["display_function_2"] = addr("Display_function_2")
    layout["desc_item1"] = addr("Function_description_max_18char")
    layout["desc_item2"] = addr("Function_description_max_18char_2")
    layout["temp_units"] = addr("Temperature_display_units")
    assoc1 = addr("Associated_function_1")
    assoc2 = addr("Associated_function_2")
    layout["assoc_function"] = assoc1
    layout["assoc_stride"] = (assoc2 - assoc1) if (assoc1 is not None and assoc2 is not None) else 2
    layout["num_pages"] = addr("Number_of_pages_Max_15")
    layout["num_channels"] = addr("Number_of_channels")

    desc_len = 18
    desc_param = model.params.get(model._param_names.get("Function_description_max_18char") or "") or {}
    ptype_name = ((model.param_types.get(desc_param.get("type") or "") or {}).get("name") or "")
    m = re.search(r"(\d+)\s*Byte", ptype_name, re.IGNORECASE)
    if m:
        desc_len = int(m.group(1))
    layout["desc_len"] = desc_len

    param_size = 0
    for proc in model.app.iter():
        if tag(proc) == "LdCtrlRelSegment" and proc.get("Size"):
            try:
                param_size = max(param_size, int(proc.get("Size")))
            except ValueError:
                pass
    layout["param_size"] = param_size or 14336

    # Module instance bases/strides come from the evaluated module instances.
    def module_info(module_name: str, base_arg: str, obj_arg: str | None = None):
        info = {"base": None, "stride": None, "obj_base": None, "obj_stride": None}
        md_id = None
        for n, mi in enumerate(model.module_instances):
            if mi["module"] == module_name:
                md_id = md_id or mi.get("module_id")
                if info["base"] is None and mi["args"].get(base_arg) is not None:
                    info["base"] = int(mi["args"][base_arg])
                if obj_arg and info["obj_base"] is None and mi["args"].get(obj_arg) is not None:
                    info["obj_base"] = int(mi["args"][obj_arg])
        if md_id is None:
            for cand_id, md in model.module_defs.items():
                if md["name"] == module_name:
                    md_id = cand_id
                    break
        if md_id is not None:
            args = model.module_defs[md_id]["args"]
            for arg in args.values():
                if arg["name"] == base_arg:
                    info["stride"] = arg["allocates"]
                if obj_arg and arg["name"] == obj_arg:
                    info["obj_stride"] = arg["allocates"]
        return md_id, info

    page_md, page_info = module_info("Page", "Area_ParamOffsBase")
    layout["page_base"] = page_info["base"] or 0
    layout["page_stride"] = page_info["stride"] or 0
    channel_md, channel_info = module_info("KNX Channel", "KNXChannel_ParamOffsBase",
                                           "KNXChannel_ObjNumberBase")
    layout["channel_base"] = channel_info["base"] or 0
    layout["channel_stride"] = channel_info["stride"] or 0
    layout["channel_obj_base"] = channel_info["obj_base"] or 0
    layout["channel_obj_stride"] = channel_info["obj_stride"] or 0

    def module_offset(md_id: str | None, param_name: str):
        pid = (model.module_param_names.get(md_id or "") or {}).get(param_name)
        return model.params.get(pid or "") or {}

    desc = module_offset(page_md, "Description_max_18_char")
    mode = module_offset(page_md, "Display_mode_of_function_page")
    show_menu = module_offset(page_md, "Show_in_bottom_menu")
    icons = module_offset(page_md, "Number_of_function_icons_Max_6")
    icon1 = module_offset(page_md, "Icon_1")
    icon2 = module_offset(page_md, "Icon_2")
    layout["page_off_desc"] = desc.get("mem_offset") or 0
    layout["page_off_mode"] = mode.get("mem_offset") or 0
    layout["page_mode_shift"] = mode.get("mem_bit") or 0
    layout["page_off_show_menu"] = show_menu.get("mem_offset") or 0
    layout["page_show_menu_shift"] = show_menu.get("mem_bit") or 0
    layout["page_off_icon_count"] = icons.get("mem_offset") or 0
    layout["page_off_icon1"] = icon1.get("mem_offset") or 0
    layout["page_off_icon2"] = icon2.get("mem_offset") or 0

    fn = module_offset(channel_md, "Function_2")
    icon = module_offset(channel_md, "Function_icon")
    cdesc = module_offset(channel_md, "Function_description_max_18_char")
    layout["channel_off_function"] = fn.get("mem_offset") or 0
    layout["channel_off_icon"] = icon.get("mem_offset") or 0
    layout["channel_off_desc"] = cdesc.get("mem_offset") or 0
    return layout


def build_icon_glyphs(model: XmlModel) -> list[str]:
    """Single character glyph per F_FunctionIcon id (empty = use the kind glyph)."""
    md_id = None
    for cand_id, md in model.module_defs.items():
        if md["name"] == "KNX Channel":
            md_id = cand_id
            break
    names = model.module_param_names.get(md_id or "") or {}
    glyphs: dict[int, str] = {}
    for param_name in ("Function_icon", "Function_icon_Scene"):
        pid = names.get(param_name)
        param = model.params.get(pid or "") or {}
        ptype = model.param_types.get(param.get("type") or "") or {}
        for value, entry in (ptype.get("enums") or {}).items():
            try:
                icon_id = int(value)
            except ValueError:
                continue
            text = entry.get("zh") or entry.get("text") or ""
            glyph = glyph_from_text(text, "")
            if icon_id not in glyphs or (glyphs[icon_id] == "" and glyph):
                if glyph or icon_id not in glyphs:
                    glyphs[icon_id] = glyph
    if not glyphs:
        return [""]
    return [glyphs.get(i, "") for i in range(max(glyphs) + 1)]


def build_home_kind_names(model: XmlModel) -> list[str]:
    """HP_IconDisplay enumeration texts (index = Display_function value)."""
    pid, _ = model.param_named("Display_function")
    ptype = model.param_types.get((model.params.get(pid or "") or {}).get("type") or "") or {}
    enums = ptype.get("enums") or {}
    count = 0
    for value in enums:
        try:
            count = max(count, int(value))
        except ValueError:
            pass
    names = []
    for value in range(count + 1):
        entry = enums.get(str(value)) or {}
        names.append((entry.get("zh") or entry.get("text") or "").strip())
    return names or [""]


def build_channel_functions(model: XmlModel) -> tuple[list[dict], list[dict]]:
    """Field layout of every KNX channel function of the XML.

    For each value of the F_Function enumeration the XML is evaluated with
    that channel function (all other parameters at their defaults), so the
    firmware can build the controls of whatever function ETS configured for a
    channel. Group object numbers are stored relative to the channel's object
    base (KNXChannel_ObjNumberBase)."""
    md_id = None
    for cand_id, md in model.module_defs.items():
        if md["name"] == "KNX Channel":
            md_id = cand_id
            break
    if md_id is None:
        return [], []
    names = model.module_param_names.get(md_id) or {}
    fn_param_id = names.get("Function_2")
    fn_param = model.params.get(fn_param_id or "") or {}
    ptype = model.param_types.get(fn_param.get("type") or "") or {}
    enum = ptype.get("enums") or {}
    default = fn_param.get("value")

    icon_glyphs = build_icon_glyphs(model)
    functions: list[dict] = []
    fields: list[dict] = []
    for value_str in sorted(enum, key=lambda v: int(v)):
        function = int(value_str)
        if function <= 0:
            continue
        model.params[fn_param_id]["value"] = str(function)
        model.evaluate()
        out = build_model(model)
        obj_base = 0
        for bind in model.binds:
            base = bind.args.get("KNXChannel_ObjNumberBase")
            if bind.owner.startswith("KNX Channel") and base is not None:
                obj_base = int(base)
                break
        channel_dev = None
        for idx, dev in enumerate(out["devices"]):
            if dev.get("channel") == 1:
                channel_dev = (idx, dev)
                break
        if channel_dev is None:
            continue
        dev_idx, dev = channel_dev
        first = len(fields)
        for field in out["fields"]:
            if field["device"] != dev_idx:
                continue
            ko_rel = field["ko"] - obj_base
            ko_fb_rel = (field["ko_fb"] - obj_base) if field["ko_fb"] else 0
            if ko_rel <= 0 or ko_rel > 0xFE or ko_fb_rel > 0xFE:
                continue
            fields.append(
                {
                    "type": field["type"],
                    "ko_rel": ko_rel,
                    "ko_fb_rel": ko_fb_rel or 0xFF,
                    "name": field["name"],
                    "dpt": field["dpt"],
                }
            )
        entry = enum[value_str]
        functions.append(
            {
                "function": function,
                "kind": dev["kind"],
                "field_first": first,
                "field_count": len(fields) - first,
                "name": (entry.get("zh") or entry.get("text") or f"功能 {function}"),
                "glyph": dev.get("glyph") or "",
            }
        )
    model.params[fn_param_id]["value"] = default
    model.evaluate()
    return functions, fields


def build_model(model: XmlModel) -> dict:
    """Turns the evaluated objects into rooms / devices / fields / panel objects."""
    rooms: list[dict] = []
    pages, page_channel_map = build_pages(model)
    for page in pages:
        rooms.append({"name": page["name"], "number": page["number"]})
    if not rooms:
        rooms.append({"name": "默认", "number": 1})

    devices: "OrderedDict[tuple, dict]" = OrderedDict()
    systems: list[dict] = []
    seen_system: set[str] = set()
    unmapped: list[dict] = []

    for bind in model.binds:
        # Panel level objects (date, time, screen, proximity, ...)
        if not bind.owner and bind.group in PANEL_SYSTEM_GROUPS:
            sys_id = SYSTEM_IDS.get(norm(bind.name_en)) or SYSTEM_IDS.get(norm(bind.function_en))
            if sys_id is None:
                unmapped.append(bind.as_dict() | {"reason": "panel object without dm_system_t"})
                continue
            if sys_id in seen_system:
                continue
            seen_system.add(sys_id)
            systems.append(
                {
                    "id": sys_id,
                    "name": truncate_utf8(bind.function_zh or bind.name_zh or bind.function_en or bind.name_en, 31),
                    "ko": bind.ko,
                    "dpt": bind.dpt,
                }
            )
            continue

        field, feedback = classify_field(bind)
        if field is None:
            unmapped.append(bind.as_dict() | {"reason": "no field type rule"})
            continue

        channel = 0
        function = 0
        icon_name = ""
        if bind.owner:
            if bind.owner.startswith("KNX Channel"):
                module_params = bind.module_params
                param_names = model.module_param_names.get(bind.module_id) or {}
                raw_fn = module_params.get("Function_2")
                try:
                    fn = int(raw_fn if raw_fn is not None else 0)
                except ValueError:
                    fn = 0
                kind = CHANNEL_FUNCTION_KIND.get(fn) or KIND_BY_FIELD.get(field, "DM_KIND_LIGHT")
                number = int(bind.args.get("KNXChannel_number") or bind.index or 1)
                channel = number
                function = fn
                desc = (module_params.get("Function_description_max_18_char") or "").strip()
                fn_text = model.enum_text(param_names.get("Function_2"), raw_fn)
                icon_name = ""
                if kind == "DM_KIND_SCENE_PANEL":
                    icon_name = model.enum_text(param_names.get("Function_icon_Scene"),
                                                module_params.get("Function_icon_Scene"))
                if not icon_name:
                    icon_name = model.enum_text(param_names.get("Function_icon"),
                                                module_params.get("Function_icon"))
                if desc:
                    name = desc
                else:
                    name = (bind.text or "").replace("{{KNXChannel_number}}", str(number))
                    name = re.sub(r"\{\{[^}]*\}\}", fn_text, name)
                    name = name.strip(" -—–")
                if not name:
                    name = f"KNX 通道 {number}"
                room = page_channel_map.get(number, 0)
                key = ("channel", bind.owner, number)
            elif bind.owner == "Page":
                continue  # page modules define the UI, not a device
            else:
                kind = KIND_BY_FIELD.get(field, "DM_KIND_SENSOR")
                name = f"{bind.owner} {bind.index}" if bind.index else bind.owner
                room = 0
                key = ("module", bind.owner, bind.index)
        else:
            group = bind.group or bind.block or "设备"
            kind = KIND_BY_FIELD.get(field, "DM_KIND_LIGHT")
            name = bind.text if (bind.text and "{{" not in bind.text) else group
            room = 0
            key = ("group", group)

        if key not in devices:
            glyph = KIND_GLYPH.get(kind, "设")
            if key[0] == "channel":
                glyph = glyph_from_text(icon_name, glyph)
            devices[key] = {
                "name": truncate_utf8(name, 23),
                "kind": kind,
                "room": room,
                "icon": KIND_ICON.get(kind, "light"),
                "glyph": glyph,
                "channel": channel,
                "function": function,
                "group": bind.group or bind.owner or "",
                "fields": OrderedDict(),
            }
        dev = devices[key]
        if dev["kind"] == "DM_KIND_SENSOR" and kind != "DM_KIND_SENSOR":
            dev["kind"] = kind
            dev["icon"] = KIND_ICON.get(kind, dev["icon"])
            dev["glyph"] = KIND_GLYPH.get(kind, dev["glyph"])

        field_name = truncate_utf8(bind.function_zh or bind.name_zh or bind.function_en or bind.name_en, 31)
        entry = dev["fields"].get(field)
        if entry is None:
            entry = {"type": field, "name": field_name, "ko": 0, "ko_fb": 0}
            dev["fields"][field] = entry
        if feedback:
            if entry["ko_fb"] == 0:
                entry["ko_fb"] = bind.ko
            elif entry["ko"] == 0:
                entry["ko"] = bind.ko
        else:
            if entry["ko"] == 0:
                entry["ko"] = bind.ko
            elif entry["ko_fb"] == 0:
                entry["ko_fb"] = bind.ko
            else:
                model.warnings.append(
                    f"KO {bind.ko} ({bind.name_en}) duplicates field {field} of device '{dev['name']}'"
                )

    ko_dpt: dict[int, str] = {}
    for bind in model.binds:
        ko_dpt.setdefault(bind.ko, bind.dpt)

    device_list: list[dict] = []
    field_list: list[dict] = []
    for dev in devices.values():
        fields = []
        for entry in dev["fields"].values():
            if entry["ko"] == 0 and entry["ko_fb"] != 0:
                entry["ko"], entry["ko_fb"] = entry["ko_fb"], 0
            if entry["ko"] == 0:
                continue
            fields.append(entry)
        if not fields:
            model.warnings.append(f"device '{dev['name']}' has no bindable field, skipped")
            continue
        dev_idx = len(device_list)
        device_list.append(
            {
                "room": dev["room"],
                "kind": dev["kind"],
                "name": dev["name"],
                "icon": dev["icon"],
                "glyph": dev["glyph"],
                "channel": dev["channel"],
                "function": dev["function"],
                "group": dev["group"],
            }
        )
        for entry in fields:
            field_list.append(
                {
                    "device": dev_idx,
                    "type": entry["type"],
                    "name": entry["name"],
                    "ko": entry["ko"],
                    "ko_fb": entry["ko_fb"],
                    "dpt": ko_dpt.get(entry["ko"], "") or ko_dpt.get(entry["ko_fb"], ""),
                }
            )

    # Home page environment items point at the model field that carries the value.
    home_items = build_home_items(model)
    for item in home_items:
        rule = HOME_ITEM_FIELDS.get(item["kind"])
        item["device"] = 0xFF
        item["field_type"] = 0xFF
        if rule is None:
            continue
        field_type, scope = rule
        match = None
        for idx, dev in enumerate(device_list):
            if not any(f["type"] == field_type for f in field_list if f["device"] == idx):
                continue
            group = (dev.get("group") or "").lower()
            if scope == "internal":
                preferred = "internal" in group or "内部" in (dev.get("group") or "")
            elif scope == "external":
                preferred = "external" in group or "外部" in (dev.get("group") or "")
            else:
                preferred = True
            if preferred:
                match = (idx, field_type)
                break
            if match is None and scope not in ("internal", "external"):
                match = (idx, field_type)
        if match is None and scope in ("internal", "external"):
            # fall back to any sensor device carrying the measurement
            for idx, dev in enumerate(device_list):
                if any(f["type"] == field_type for f in field_list if f["device"] == idx):
                    match = (idx, field_type)
                    break
        if match is not None:
            item["device"], item["field_type"] = match

    nav = []
    for name in ("Associated_function_1", "Associated_function_2", "Associated_function_3",
                 "Associated_function_4"):
        _, param = model.param_named(name)
        try:
            value = int((param or {}).get("value") or 0)
        except (TypeError, ValueError):
            value = 0
        nav.append(value if 1 <= value <= 95 else 0)

    return {
        "rooms": rooms,
        "devices": device_list,
        "fields": field_list,
        "systems": systems,
        "pages": pages,
        "home_items": home_items,
        "nav": nav,
        "unmapped": unmapped,
    }


def load_ets_ko_names(header_path: Path) -> dict[int, str]:
    """Group object number -> name of the ETS application header
    (KNX_Smart_Panel_720.h: "#define KoSwitch_control 388")."""
    names: dict[int, str] = {}
    if not header_path.exists():
        return names
    for line in header_path.read_text(encoding="utf-8", errors="replace").splitlines():
        m = re.match(r"^#define\s+(Ko\w+)\s+(\d+)\s*$", line.strip())
        if m:
            names.setdefault(int(m.group(2)), m.group(1))
    return names


def ko_ref(number: int, ko_names: dict[int, str]) -> str:
    """C expression of a group object number: the KoXxx name of the ETS
    application header when it defines that object, the number otherwise."""
    name = ko_names.get(number) if number else None
    return name if name else str(number)


def build_param_defaults(model: XmlModel) -> dict:
    """Default ETS parameter image (address -> byte) of the application: the XML
    default values of the parameters the firmware reads, laid out with the
    addresses of KNX_Smart_Panel_720.h. It is used while the device has not been
    programmed by ETS."""
    image: dict[int, int] = {}

    def put_bits(addr: int, shift: int, width: int, value: int) -> None:
        mask = ((1 << width) - 1) << shift
        image[addr] = (image.get(addr, 0) & ~mask) | ((value << shift) & mask)

    def put_text(addr: int, size: int, text: str) -> None:
        for i, byte in enumerate(text.encode("utf-8")[:size]):
            if byte:
                image[addr + i] = byte

    def put_param(param: dict, value, offset: int) -> None:
        if not param or value is None:
            return
        ptype = (model.param_types.get(param.get("type") or "") or {}).get("name") or ""
        if "TxT" in ptype:
            m = re.search(r"(\d+)Byte", ptype)
            put_text(offset, int(m.group(1)) if m else 18, str(value))
            return
        try:
            num = int(str(value).strip())
        except ValueError:
            return
        shift = param.get("mem_bit") or 0
        bits = int(param.get("bits") or 0)
        put_bits(offset, shift, bits if bits else ((8 - shift) if shift else 8), num)

    for name in (
        "Display_function",
        "Display_function_2",
        "Temperature_display_units",
        "Associated_function_1",
        "Associated_function_2",
        "Associated_function_3",
        "Associated_function_4",
        "Number_of_pages_Max_15",
        "Number_of_channels",
        "Function_description_max_18char",
        "Function_description_max_18char_2",
        # Panel position used by the home weather card (latitude / longitude
        # degrees and minutes, hemisphere bits and the location text).
        "Latitude",
        "Latitude_in_degrees_0_90",
        "Latitude_in_minutes_0_59",
        "Longitude",
        "Longitude_in_degrees_0_180",
        "Longitude_in_minutes_0_59",
        "Latitude_longitude_setting_location",
        # Time zone used by the clock page (UTC +08:00 by default in the XML).
        "Time_difference_from_Universal_Time_UTC",
    ):
        _, param = model.param_named(name)
        if param is None or param.get("mem_offset") is None:
            continue
        put_param(param, param.get("value"), int(param["mem_offset"]))

    md_ids = {md["name"]: md_id for md_id, md in model.module_defs.items()}
    for mi in model.module_instances:
        module = mi["module"]
        if module not in ("Page", "KNX Channel"):
            continue
        base = None
        for key, value in mi["args"].items():
            if key.endswith("ParamOffsBase"):
                base = int(value)
        if base is None:
            continue
        names = model.module_param_names.get(md_ids.get(module) or "") or {}

        def module_param(param_name: str):
            param = model.params.get(names.get(param_name) or "") or {}
            offset = param.get("mem_offset")
            if offset is None:
                return None, 0
            return param, base + int(offset)

        if module == "Page":
            # Icon_1 and Function_4 share one byte: only the one selected by
            # the display mode is written.
            mode = str(mi["params"].get("Display_mode_of_function_page") or "0").strip()
            wanted = ["Description_max_18_char", "Display_mode_of_function_page",
                      "Show_in_bottom_menu", "Number_of_function_icons_Max_6"]
            if mode == "1":
                wanted += [f"Icon_{i}" for i in range(1, 7)]
            else:
                wanted += ["Function_4"]
        else:
            wanted = ["Function_2", "Function_icon", "Function_description_max_18_char"]

        for param_name in wanted:
            param, offset = module_param(param_name)
            if param is not None:
                put_param(param, mi["params"].get(param_name), offset)
    return image


def attach_runtime_tables(model: XmlModel, out: dict, header_path: Path | None = None) -> None:
    """Adds the runtime ETS parameter layout and the per-function channel
    templates to the evaluated model (re-evaluates the XML internally)."""
    if header_path is None:
        header_path = Path(__file__).resolve().parent.parent / "KNX_Smart_Panel_720.h"
    out["ets"] = build_ets_layout(model)
    out["ko_names"] = load_ets_ko_names(header_path)
    out["param_defaults"] = build_param_defaults(model)
    out["icon_glyphs"] = build_icon_glyphs(model)
    out["home_kind_names"] = build_home_kind_names(model)
    functions, fields = build_channel_functions(model)
    out["channel_functions"] = functions
    out["channel_fields"] = fields


# ------------------------------------------------------------------ emit C


def emit_header(model: XmlModel, out: dict) -> str:
    ets = out["ets"]
    lines = [
        "/* Generated by tools/gen_device_model.py - do not edit. */",
        f"/* Source: KNX_Smart_Panel_720.xml, ApplicationProgram {model.app_id}, version {model.app_version}. */",
        "#pragma once",
        "",
        "#include <stdint.h>",
        '#include "device_model.h"',
        "",
        f'#define DM_XML_APP_ID "{model.app_id}"',
        f"#define DM_XML_APP_VERSION {model.app_version}",
        f'#define DM_XML_SOURCE_SHA256 "{model.sha256[:16]}"',
        "",
        f"#define DM_XML_ROOM_COUNT {len(out['rooms'])}",
        f"#define DM_XML_DEVICE_COUNT {len(out['devices'])}",
        f"#define DM_XML_FIELD_COUNT {len(out['fields'])}",
        f"#define DM_XML_SYSTEM_COUNT {len(out['systems'])}",
        f"#define DM_XML_PAGE_COUNT {max(1, len(out['pages']))}",
        "",
        "typedef struct {",
        "    const char *name;   /* page / room name */",
        "    uint8_t number;     /* page number in the XML */",
        "} dm_xml_room_t;",
        "",
        "typedef struct {",
        "    uint8_t room;       /* index into dm_xml_rooms */",
        "    uint8_t kind;       /* dm_device_kind_t */",
        "    const char *name;",
        "    const char *icon;",
        "    const char *glyph;  /* display glyph taken from the XML icon name */",
        "    uint8_t channel;    /* KNX channel number (0 = not a KNX channel) */",
        "    uint8_t function;   /* KNX channel function (F_Function), 0 = none */",
        "} dm_xml_device_t;",
        "",
        "typedef struct {",
        "    uint8_t device;     /* index into dm_xml_devices */",
        "    uint8_t type;       /* dm_field_type_t */",
        "    const char *name;",
        "    uint16_t ko;        /* command / main group object number */",
        "    uint16_t ko_fb;     /* status / feedback group object number (0 = none) */",
        "    const char *dpt;    /* DPT shared by ko and ko_fb */",
        "} dm_xml_field_t;",
        "",
        "typedef struct {",
        "    uint8_t id;         /* dm_system_t */",
        "    const char *name;",
        "    uint16_t ko;",
        "    const char *dpt;",
        "} dm_xml_system_t;",
        "",
        "extern const dm_xml_room_t dm_xml_rooms[DM_XML_ROOM_COUNT];",
        "extern const dm_xml_device_t dm_xml_devices[DM_XML_DEVICE_COUNT];",
        "extern const dm_xml_field_t dm_xml_fields[DM_XML_FIELD_COUNT];",
        "extern const dm_xml_system_t dm_xml_systems[DM_XML_SYSTEM_COUNT];",
        "",
        "/* ---- ETS parameter memory layout ----",
        " * The single occurrence parameters (Display_function, Associated_function_1..4,",
        " * Number_of_pages_Max_15, Number_of_channels, Temperature_display_units, ...) and",
        " * the group objects are addressed with the macros of knxprod.h, which keeps the",
        " * names and addresses of KNX_Smart_Panel_720.h. Only the repeated Page / KNX",
        " * Channel module instances are laid out here: the ETS header does not export",
        " * them, the positions come from the module definitions of the XML. */",
        "",
        f"#define DM_XML_PARAM_SIZE {ets['param_size']}",
        f"#define DM_XML_PARAM_DESC_ITEM1 {ets['desc_item1']}",
        f"#define DM_XML_PARAM_DESC_ITEM2 {ets['desc_item2']}",
        f"#define DM_XML_PARAM_DESC_LEN {ets['desc_len']}",
        f"#define DM_XML_PAGE_PARAM_BASE {ets['page_base']}",
        f"#define DM_XML_PAGE_PARAM_STRIDE {ets['page_stride']}",
        f"#define DM_XML_PAGE_OFF_DESC {ets['page_off_desc']}",
        f"#define DM_XML_PAGE_OFF_MODE {ets['page_off_mode']}",
        f"#define DM_XML_PAGE_MODE_SHIFT {ets['page_mode_shift']}",
        f"#define DM_XML_PAGE_OFF_SHOW_MENU {ets['page_off_show_menu']}",
        f"#define DM_XML_PAGE_SHOW_MENU_SHIFT {ets['page_show_menu_shift']}",
        f"#define DM_XML_PAGE_OFF_ICON_COUNT {ets['page_off_icon_count']}",
        f"#define DM_XML_PAGE_OFF_ICON1 {ets['page_off_icon1']}",
        f"#define DM_XML_PAGE_OFF_ICON2 {ets['page_off_icon2']}",
        f"#define DM_XML_CHANNEL_PARAM_BASE {ets['channel_base']}",
        f"#define DM_XML_CHANNEL_PARAM_STRIDE {ets['channel_stride']}",
        f"#define DM_XML_CHANNEL_OFF_FUNCTION {ets['channel_off_function']}",
        f"#define DM_XML_CHANNEL_OFF_ICON {ets['channel_off_icon']}",
        f"#define DM_XML_CHANNEL_OFF_DESC {ets['channel_off_desc']}",
        f"#define DM_XML_CHANNEL_OBJ_BASE {ets['channel_obj_base']}",
        f"#define DM_XML_CHANNEL_OBJ_STRIDE {ets['channel_obj_stride']}",
        "",
        f"#define DM_XML_CHANNEL_FUNCTION_COUNT {max(1, len(out['channel_functions']))}",
        f"#define DM_XML_CHANNEL_FIELD_COUNT {max(1, len(out['channel_fields']))}",
        f"#define DM_XML_ICON_COUNT {max(1, len(out['icon_glyphs']))}",
        f"#define DM_XML_HOME_KIND_COUNT {max(1, len(out['home_kind_names']))}",
        "",
        "/* XML default parameter image (addresses of KNX_Smart_Panel_720.h): the",
        " * parameter memory the knxprod.h accessors read while the device has not",
        " * been programmed by ETS. */",
        "extern const uint8_t dm_xml_param_defaults[DM_XML_PARAM_SIZE];",
        "",
        "/* Field layout of one KNX channel function; group object numbers are",
        " * relative to the channel object base (KO = base + ko_rel). */",
        "typedef struct {",
        "    uint8_t type;       /* dm_field_type_t */",
        "    uint8_t ko_rel;     /* relative command / main group object number */",
        "    uint8_t ko_fb_rel;  /* relative status object or 0xFF */",
        "    const char *name;",
        "    const char *dpt;",
        "} dm_xml_channel_field_t;",
        "",
        "typedef struct {",
        "    uint8_t function;      /* F_Function value (Function_2) */",
        "    uint8_t kind;          /* dm_device_kind_t */",
        "    uint8_t field_first;   /* index into dm_xml_channel_fields */",
        "    uint8_t field_count;",
        "    const char *name;      /* function name, e.g. 开关 */",
        "    const char *glyph;     /* default icon glyph of the function */",
        "} dm_xml_channel_function_t;",
        "",
        "extern const dm_xml_channel_function_t dm_xml_channel_functions[DM_XML_CHANNEL_FUNCTION_COUNT];",
        "extern const dm_xml_channel_field_t dm_xml_channel_fields[DM_XML_CHANNEL_FIELD_COUNT];",
        "/* F_FunctionIcon id -> display glyph (empty = use the device kind glyph). */",
        "extern const char *const dm_xml_icon_glyphs[DM_XML_ICON_COUNT];",
        "/* HP_IconDisplay value -> text of the home page display function. */",
        "extern const char *const dm_xml_home_kind_names[DM_XML_HOME_KIND_COUNT];",
        "",
    ]
    return "\n".join(lines)


def c_str(text: str) -> str:
    return '"' + text.replace("\\", "\\\\").replace('"', '\\"') + '"'


def emit_source(model: XmlModel, out: dict) -> str:
    ko = out.get("ko_names") or {}
    lines = [
        "/* Generated by tools/gen_device_model.py - do not edit. */",
        f"/* Source: KNX_Smart_Panel_720.xml, evaluated with the XML default parameters.",
        f" * ApplicationProgram {model.app_id} v{model.app_version}, sha256 {model.sha256[:16]}. */",
        '#include "device_model_xml.h"',
        '#include "knxprod.h"',
        "",
        "const dm_xml_room_t dm_xml_rooms[DM_XML_ROOM_COUNT] = {",
    ]
    for room in out["rooms"]:
        lines.append(f"    {{{c_str(room['name'])}, {room['number']}}},")
    lines += ["};", "", "const dm_xml_device_t dm_xml_devices[DM_XML_DEVICE_COUNT] = {"]
    for dev in out["devices"]:
        lines.append(
            f"    {{{dev['room']}, {dev['kind']}, {c_str(dev['name'])}, {c_str(dev['icon'])}, "
            f"{c_str(dev['glyph'])}, {dev['channel']}, {dev['function']}}},"
        )
    lines += ["};", "", "const dm_xml_field_t dm_xml_fields[DM_XML_FIELD_COUNT] = {"]
    for f in out["fields"]:
        lines.append(
            f"    {{{f['device']}, {f['type']}, {c_str(f['name'])}, {ko_ref(f['ko'], ko)}, "
            f"{ko_ref(f['ko_fb'], ko)}, {c_str(f['dpt'])}}},"
        )
    lines += ["};", "", "const dm_xml_system_t dm_xml_systems[DM_XML_SYSTEM_COUNT] = {"]
    for s in out["systems"]:
        lines.append(f"    {{{s['id']}, {c_str(s['name'])}, {ko_ref(s['ko'], ko)}, {c_str(s['dpt'])}}},")
    lines += ["};", ""]

    functions = out.get("channel_functions") or []
    fields = out.get("channel_fields") or []
    if fields:
        lines.append("const dm_xml_channel_field_t dm_xml_channel_fields[DM_XML_CHANNEL_FIELD_COUNT] = {")
        for f in fields:
            lines.append(
                f"    {{{f['type']}, {f['ko_rel']}, {f['ko_fb_rel']}, {c_str(f['name'])}, {c_str(f['dpt'])}}},"
            )
        lines += ["};", ""]
    else:
        lines += ["const dm_xml_channel_field_t dm_xml_channel_fields[1] = { {0, 0, 0xFF, \"\", \"\"} };", ""]
    if functions:
        lines.append("const dm_xml_channel_function_t dm_xml_channel_functions[DM_XML_CHANNEL_FUNCTION_COUNT] = {")
        for fn in functions:
            lines.append(
                f"    {{{fn['function']}, {fn['kind']}, {fn['field_first']}, {fn['field_count']}, "
                f"{c_str(fn['name'])}, {c_str(fn['glyph'])}}},"
            )
        lines += ["};", ""]
    else:
        lines += ["const dm_xml_channel_function_t dm_xml_channel_functions[1] = { {0, 0, 0, 0, \"\", \"\"} };", ""]

    glyphs = out.get("icon_glyphs") or [""]
    glyph_list = ", ".join(c_str(g) for g in glyphs) or '""'
    lines += [f"const char *const dm_xml_icon_glyphs[DM_XML_ICON_COUNT] = {{ {glyph_list} }};", ""]
    kind_names = out.get("home_kind_names") or [""]
    kind_list = ", ".join(c_str(n) for n in kind_names) or '""'
    lines += [f"const char *const dm_xml_home_kind_names[DM_XML_HOME_KIND_COUNT] = {{ {kind_list} }};", ""]

    defaults = out.get("param_defaults") or {}
    lines += [
        "/* XML default parameter image, laid out with the parameter addresses of",
        " * KNX_Smart_Panel_720.h (knxprod.h). Used while the device has no ETS",
        " * download, so the firmware always reads parameters the same way. */",
        "const uint8_t dm_xml_param_defaults[DM_XML_PARAM_SIZE] = {",
    ]
    for addr in sorted(defaults):
        if defaults[addr]:
            lines.append(f"    [{addr}] = 0x{defaults[addr]:02X},")
    lines += ["};", ""]
    return "\n".join(lines)


def print_model(model: XmlModel, out: dict) -> None:
    print(f"ApplicationProgram {model.app_id} v{model.app_version} (xml sha256 {model.sha256[:16]})")
    print(f"module instances: {len(model.module_instances)}, active objects: {len(model.binds)}")
    print(f"rooms: {len(out['rooms'])}")
    for i, room in enumerate(out["rooms"]):
        print(f"  [{i}] {room['name']!r} (page {room['number']})")
    print(f"devices: {len(out['devices'])}")
    for i, dev in enumerate(out["devices"]):
        print(
            f"  [{i}] room={dev['room']} {dev['kind']} {dev['name']!r} icon={dev['icon']} "
            f"glyph={dev['glyph']!r} channel={dev['channel']} function={dev['function']}"
        )
    print(f"fields: {len(out['fields'])}")
    for f in out["fields"]:
        fb = f", fb=KO {f['ko_fb']}" if f["ko_fb"] else ""
        print(f"  dev[{f['device']}] {f['type']:24s} {f['name']!r} KO {f['ko']}{fb} DPT {f['dpt']}")
    print(f"panel (system) objects: {len(out['systems'])}")
    for s in out["systems"]:
        print(f"  {s['id']:28s} {s['name']!r} KO {s['ko']} DPT {s['dpt']}")
    print(f"function pages: {len(out['pages'])}")
    for page in out["pages"]:
        mode = "single" if page["display_mode"] == 0 else "multi"
        print(
            f"  page {page['number']} {page['name']!r} mode={mode} single_channel={page['single_channel']} "
            f"icon_slots={page['icon_slots']} icons={page['icons']} "
            f"show_in_menu={page['show_in_menu']}"
        )
    print(f"home page items: {len(out['home_items'])}")
    for item in out["home_items"]:
        print(
            f"  kind={item['kind']} {item['name']!r} unit={item['unit']!r} "
            f"device={item['device']} field_type={item['field_type']}"
        )
    print(f"navigation functions: {out['nav']}")
    ets = out.get("ets") or {}
    if ets:
        print("ets parameter layout:")
        print("  " + ", ".join(f"{k}={v}" for k, v in ets.items()))
    print(f"channel functions: {len(out.get('channel_functions') or [])}, "
          f"fields: {len(out.get('channel_fields') or [])}, "
          f"icon glyphs: {len(out.get('icon_glyphs') or [])}")
    for fn in out.get("channel_functions") or []:
        print(f"  function {fn['function']:2d} {fn['name']!r} kind={fn['kind']} glyph={fn['glyph']!r} "
              f"fields={fn['field_count']}")

    for u in out["unmapped"]:
        print(f"  unmapped KO {u['ko']} {u['name']!r} / {u['function']!r} ({u['reason']})")
    for w in model.warnings:
        print(f"  warning: {w}")


def main() -> int:
    root = Path(__file__).resolve().parent.parent
    parser = argparse.ArgumentParser(description="Generate the device model from KNX_Smart_Panel_720.xml")
    parser.add_argument("--xml", type=Path, default=root / "KNX_Smart_Panel_720.xml")
    parser.add_argument("--header", type=Path, default=root / "components/device_model/include/device_model_xml.h")
    parser.add_argument("--source", type=Path, default=root / "components/device_model/device_model_xml.c")
    parser.add_argument("--dump", action="store_true", help="print the evaluated model")
    parser.add_argument("--json", type=Path, help="write the evaluated model as JSON")
    parser.add_argument("--no-write", action="store_true", help="do not write the C files")
    args = parser.parse_args()

    model = XmlModel(args.xml)
    model.evaluate()
    out = build_model(model)
    attach_runtime_tables(model, out)

    if args.dump:
        print_model(model, out)
    else:
        print(
            f"model: {len(out['rooms'])} room(s), {len(out['devices'])} device(s), "
            f"{len(out['fields'])} field(s), {len(out['systems'])} panel object(s), "
            f"{len(out['pages'])} page(s), {len(out['home_items'])} home item(s)"
        )
        for u in out["unmapped"]:
            print(f"  unmapped KO {u['ko']} {u['name']!r} ({u['reason']})")
        for w in model.warnings:
            print(f"  warning: {w}")

    if not args.no_write:
        args.header.parent.mkdir(parents=True, exist_ok=True)
        args.header.write_text(emit_header(model, out), encoding="utf-8", newline="\n")
        args.source.write_text(emit_source(model, out), encoding="utf-8", newline="\n")
        print(f"wrote {args.header} and {args.source}")

    if args.json:
        data = dict(out)
        data["application"] = model.app_id
        data["version"] = model.app_version
        data["sha256"] = model.sha256
        data["objects"] = [b.as_dict() for b in model.binds]
        args.json.write_text(json.dumps(data, indent=2, ensure_ascii=False), encoding="utf-8")
    return 0


if __name__ == "__main__":
    sys.exit(main())
