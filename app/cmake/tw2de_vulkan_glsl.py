#!/usr/bin/env python3
"""Rewrite one deko3d host GLSL shader as Vulkan GLSL for OunceVK.

The Switch host shaders were written for plume's deko3d backend: bindless
sampler handles, gl_VertexID, and uniform blocks. plume's Vulkan backend binds
separate texture and sampler heaps, push constants, and gl_VertexIndex.
"""
from __future__ import annotations

import argparse
import re
import sys

UTILITY = {
    "present_vs",
    "present_ps",
    "notice_ps",
    "popup_ps",
    "depth_resolve_ps",
    "depth_resolve_ms_ps",
    "texture_mip_ps",
    "resolve_copy_ps",
    "resolve_copy_ms_ps",
    "depth_downsample_ps",
    "fullscreen_vs",
    "fsr1_rcas_ps",
    "early_upscale_ps",
    "early_easu_ps",
    "present_lanczos_ps",
    "present_easu_ps",
}
DRAW = {
    "lanczos2_ps",
    "upscale_l15_ps",
    "upscale_bilinear_ps",
    "fsr1_easu_ps",
    "rectangle_list_gs",
    "point_sprite_gs",
}


def split_args(text: str) -> list[str]:
    args: list[str] = []
    depth = 0
    start = 0
    for i, ch in enumerate(text):
        if ch in "([{":
            depth += 1
        elif ch in ")]}":
            depth -= 1
        elif ch == "," and depth == 0:
            args.append(text[start:i].strip())
            start = i + 1
    tail = text[start:].strip()
    if tail:
        args.append(tail)
    return args


def rewrite_samplers(src: str, tex: str, samp: str, utex: str | None) -> str:
    pattern = re.compile(r"\b(sampler2D|usampler2D)\s*\(")

    def repl_at(match: re.Match[str]) -> str:
        kind = match.group(1)
        i = match.end()
        depth = 1
        while i < len(src) and depth:
            if src[i] == "(":
                depth += 1
            elif src[i] == ")":
                depth -= 1
            i += 1
        inner = src[match.end() : i - 1].strip()
        texture_index = "0u"
        sampler_index = "0u"
        dkh = re.fullmatch(r"dkh\s*\((.*)\)", inner, re.S)
        packed = re.fullmatch(r"uvec2\s*\((.*)\)", inner, re.S)
        if dkh:
            parts = split_args(dkh.group(1))
            if len(parts) != 2:
                raise SystemExit(f"dkh arity: {inner}")
            texture_index, sampler_index = parts
        elif packed:
            parts = split_args(packed.group(1))
            if len(parts) != 2:
                raise SystemExit(f"uvec2 arity: {inner}")
            word = parts[0]
            # Handles with a sampler in bits 20-31, or a plain texture index.
            if "<<" in word or "|" in word:
                texture_index = f"(({word}) & 0xFFFFFu)"
                sampler_index = f"((({word}) >> 20u) & 0xFFFu)"
            else:
                texture_index = word
                sampler_index = "0u"
        else:
            raise SystemExit(f"unhandled sampler constructor: {kind}({inner})")
        heap = utex if kind == "usampler2D" else tex
        if heap is None:
            raise SystemExit(f"{kind} needs an unsigned texture heap")
        return (
            f"{kind}({heap}[nonuniformEXT(uint({texture_index}))], "
            f"{samp}[nonuniformEXT(uint({sampler_index}))])"
        )

    out = []
    pos = 0
    for match in pattern.finditer(src):
        if match.start() < pos:
            continue
        out.append(src[pos : match.start()])
        # repl_at closes over src, so feed it the original match.
        out.append(repl_at(match))
        # Advance past the constructor this match opened.
        i = match.end()
        depth = 1
        while i < len(src) and depth:
            if src[i] == "(":
                depth += 1
            elif src[i] == ")":
                depth -= 1
            i += 1
        pos = i
    out.append(src[pos:])
    return "".join(out)


def push_constants(src: str) -> str:
    return re.sub(
        r"layout\s*\(\s*std140\s*,\s*binding\s*=\s*5\s*\)\s*uniform",
        "layout(push_constant) uniform",
        src,
    )


def remap_draw_ubos(src: str) -> str:
    src = re.sub(
        r"layout\s*\(\s*binding\s*=\s*1\s*,\s*std140\s*\)\s*uniform",
        "layout(set = 6, binding = 0, std140) uniform",
        src,
    )
    src = re.sub(
        r"layout\s*\(\s*binding\s*=\s*2\s*,\s*std140\s*\)\s*uniform",
        "layout(set = 7, binding = 0, std140) uniform",
        src,
    )
    return src


def heap_decls(kind: str) -> str:
    if kind == "utility":
        return (
            "#extension GL_EXT_nonuniform_qualifier : require\n"
            "layout(set = 0, binding = 0) uniform texture2D g_Texture2D[];\n"
            "layout(set = 1, binding = 0) uniform sampler g_Sampler[];\n"
            "layout(set = 2, binding = 0) uniform utexture2D g_UTexture2D[];\n"
        )
    if kind == "draw":
        return (
            "#extension GL_EXT_nonuniform_qualifier : require\n"
            "layout(set = 0, binding = 0) uniform texture2D g_Texture2D[];\n"
            "layout(set = 3, binding = 0) uniform sampler g_Sampler[];\n"
        )
    if kind == "readback":
        return (
            "#extension GL_EXT_nonuniform_qualifier : require\n"
            "layout(set = 0, binding = 0) uniform texture2D g_Texture2D[];\n"
            "layout(set = 0, binding = 1) uniform sampler g_ReadbackSampler;\n"
        )
    return ""


def inline_sampler_locals(src: str) -> str:
    pattern = re.compile(
        r"^[ \t]*(sampler2D|usampler2D)\s+(\w+)\s*=\s*((?:sampler2D|usampler2D)\s*\(.*\))\s*;[ \t]*\n",
        re.M,
    )
    while True:
        match = pattern.search(src)
        if not match:
            return src
        name = match.group(2)
        expr = match.group(3)
        src = src[: match.start()] + src[match.end() :]
        src = re.sub(rf"\b{name}\b", f"({expr})", src)


def convert(stem: str, src: str) -> str:
    src = src.replace("gl_VertexID", "gl_VertexIndex")
    src = re.sub(r"^#extension GL_ARB_bindless_texture : require\n", "", src, flags=re.M)
    src = re.sub(r"^#define dkh\(.*\n", "", src, flags=re.M)
    src = re.sub(
        r"#ifndef SPIRV_CROSS_CONSTANT_ID_905\n#define SPIRV_CROSS_CONSTANT_ID_905 4294967295u\n#endif\n"
        r"const uint g_gsOutputs = SPIRV_CROSS_CONSTANT_ID_905;",
        "layout(constant_id = 905) const uint g_gsOutputs = 4294967295u;",
        src,
    )

    if stem in UTILITY:
        kind = "utility"
        tex, samp, utex = "g_Texture2D", "g_Sampler", "g_UTexture2D"
        src = push_constants(src)
    elif stem in DRAW:
        kind = "draw"
        tex, samp, utex = "g_Texture2D", "g_Sampler", None
        src = remap_draw_ubos(src)
    elif stem == "stream_convert_cs":
        kind = "compute"
        tex = samp = utex = None
        src = push_constants(src)
        src = src.replace(
            "layout(binding = 0, std430) buffer type_RWByteAddressBuffer\n{\n    uint _m0[];\n} g_Buffers[3];",
            "layout(set = 0, binding = 0, std430) buffer type_RWByteAddressBuffer\n{\n    uint _m0[];\n} g_Buffers[];",
        )
        src = re.sub(
            r"g_Buffers\[([^\]]+)\]",
            r"g_Buffers[nonuniformEXT(uint(\1))]",
            src,
        )
    elif stem == "target_readback_cs":
        kind = "readback"
        tex, samp, utex = "g_Texture2D", "g_ReadbackSampler", None
        src = push_constants(src)
        src = src.replace(
            "layout(binding = 0, std430) buffer type_RWByteAddressBuffer",
            "layout(set = 1, binding = 0, std430) buffer type_RWByteAddressBuffer",
        )
        # Point sampling uses sampler 0. The readback layout has no sampler set,
        # so pair the texture with a built-in. Replaced after the generic rewrite.
    elif stem.startswith("fsr3_"):
        kind = "fsr3"
        tex = samp = utex = None
        src = re.sub(
            r"layout\s*\(\s*binding\s*=",
            "layout(set = 0, binding =",
            src,
        )
    else:
        raise SystemExit(f"unknown host shader {stem}")

    if tex:
        src = rewrite_samplers(src, tex, samp if samp else "g_Sampler", utex)
        if kind == "readback":
            src = src.replace("g_ReadbackSampler[nonuniformEXT(uint(0u))]", "g_ReadbackSampler")
        src = inline_sampler_locals(src)
        # EASU_TEXEL's parameters are named x and y. After the sampler local is
        # inlined, the body contains the swizzle .x, which the macro would replace.
        src = src.replace("#define EASU_TEXEL(x, y)", "#define EASU_TEXEL(tx, ty)")
        src = src.replace("ivec2(x, y)", "ivec2(tx, ty)")

    decls = heap_decls(kind)
    if decls:
        src = src.replace("#version 460\n", "#version 460\n" + decls, 1)
    if "nonuniformEXT" in src and "GL_EXT_nonuniform_qualifier" not in src:
        src = src.replace("#version 460\n", "#version 460\n#extension GL_EXT_nonuniform_qualifier : require\n", 1)
    return src


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("src")
    parser.add_argument("dst")
    parser.add_argument("--stem", required=True)
    args = parser.parse_args()
    text = open(args.src, encoding="utf-8").read()
    open(args.dst, "w", encoding="utf-8").write(convert(args.stem, text))
    return 0


if __name__ == "__main__":
    sys.exit(main())
