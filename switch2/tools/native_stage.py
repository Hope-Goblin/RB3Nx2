"""Elide device-only programming inside verified TU5 back-buffer draws.

Each original function is checked separately. Side effects such as material
refresh, forced culling and rotating the batch index remain in guest code.
The capture layer decides per call whether it owns this particular draw.
"""
import hashlib


def _guard(lr, func, kind, reg):
    prefix = f"ctx.lr = 0x{lr};\n\t"
    call = func + "(ctx, base);"
    record = ("band3_stage_shader(base, ctx.r4.u32, ctx.r5.u64, ctx.r6.u32);\n\t"
              if func == "RndShader__Cache" else "")
    return (prefix + call,
            prefix + record + f"if (!band3_stage_native(base, {kind}, ctx.r{reg}.u32)) " + call)


_cull = "ctx.lr = 0x824A91BC;\n\tRndRenderState__SetCullMode(ctx, base);"
_batch = ("ctx.lr = 0x8273F56C;\n\tRndShader__SelectConfig(ctx, base);\n\t"
          "// lwz r30,0(r27)\n\tctx.r30.u64 = ")
_head = "REX_LOAD_U32(ctx.r27.u32 + 0);"
_advance = "ctx.lr = 0x8274FE6C;\n\tObjDirItr_Hmx_Object__op_inc(ctx, base);"
SITES = {
    # The end-of-song script visits thousands of objects before the next
    # display boundary. Poll the mixer only after advancing the iterator.
    "ObjectDir__Iterate": (
        "6e21d94a50e2935fc80d1bd7deb4772478a2723dbf1e4c2f9cf61b3d5e24fa83",
        _advance, _advance + "\n\tband3_stage_objects();"),
    "RndShaderStandard__Select": (
        "d548871241144b1ad271a174089875c565565f34c1f8092a0b3a84d09a2aed61",
        *_guard("824A8160", "RndShader__Cache", 1, 6)),
    "RndShaderMultimesh__Select": (
        "e70b06631007d90136505c70e7677119941a6f3ddff9524a18481d254d8d0102",
        *_guard("824A66E0", "RndShader__Cache", 2, 6)),
    "NgMat__SetupShader": (
        "64f10200c59e8f770ad1ec8563070794eafdc84ccfc0793524f6c225ce899ca1",
        *_guard("824AA0A0", "NgMat__SetupAmbient", 3, 3)),
    "NgMat__SetBasicState": (
        "be068a8c5f94641389436286bc548b660b07cc5b81798e183a700c98d026de0c",
        _cull, _cull + "\n\tif (band3_stage_native(base, 4, ctx.r30.u32)) goto loc_824A935C;"),
    "DxMultiMesh__DrawBatchedNewGfx": (
        "5ab847e3e1c021c5aa2c0ef92525ccba4843fff1e081e4559c43890e47221208",
        _batch + _head,
        _batch + "band3_stage_native(base, 5, ctx.r29.u32) ? ctx.r27.u64 : " + _head),
}


def apply(text, original):
    changed = False
    for name, (digest, old, new) in SITES.items():
        marker = "DEFINE_REX_FUNC(" + name + ") {"
        if marker not in original or original.count(marker) != 1:
            continue
        start = original.index(marker)
        stop = original.find("\n}", start)
        if stop < 0 or hashlib.sha256(original[start:stop].encode()).hexdigest() != digest:
            continue
        if text.count(marker) != 1:
            continue
        start = text.index(marker)
        stop = text.find("\n}", start)
        if stop < 0 or text.count(old, start, stop) != 1:
            continue
        text = text[:start] + text[start:stop].replace(old, new) + text[stop:]
        changed = True
    if changed:
        return ('extern "C" {\nbool band3_stage_native(const unsigned char*, unsigned, unsigned) noexcept;\n'
                'void band3_stage_objects();\n'
                'void band3_stage_shader(const unsigned char*, unsigned, unsigned long long, unsigned) noexcept;\n}\n' + text)
    return text
