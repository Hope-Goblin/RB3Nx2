# SPDX-License-Identifier: GPL-2.0-only
"""Keep temporary PPC registers private to verified non-yielding hot loops.

Each accepted TU5 call tree has only fixed direct callees, no MMIO, waits,
callbacks or traps. The generated code, stack accesses, big-endian memory
operations and FP control routines run in the same order. Only the host's
register backing changes. Every referenced register is copied back. The
public entry and its __imp__ symbol retain their normal signatures.
"""
import hashlib
from pathlib import Path
import re


_GROUPS = {
    "FlangerEffect__Process": ("__savegprlr_21","__savefpr_21","_sin","__restfpr_21","__restgprlr_21"),
    "CompressionEffect__Process": ("__savefpr_24","__restfpr_24"),
    "DelayEffect__Process": ("__savegprlr_29","__restgprlr_29"),
    "EQEffect__Process": (),
}
# Direct helper calls are listed before their callers. Never cache a
# result across game updates or change the precision of a matrix or sample.
_GROUPS.update({
    "decode_packed_entry_number": ("__savegprlr_27","__restgprlr_27","oggpack_look","oggpack_adv"),
    "vorbis_book_decode": ("__savegprlr_27","__restgprlr_27","oggpack_look","oggpack_adv","decode_packed_entry_number"),
    "vorbis_book_decodev_add": ("__savegprlr_26","__restgprlr_26","__savegprlr_27","__restgprlr_27",
                                "oggpack_look","oggpack_adv","decode_packed_entry_number"),
    "_Multiply_Matrix3": ("__savefpr_24","__restfpr_24"),
    "rb3_Multiply_824EF508": ("__savefpr_24","__restfpr_24","_Multiply_Matrix3"),
    "DxShaderMgr__SetVConstant_82735C68": (),
    "DxShaderMgr__SetPConstant_82735F00": (),
    "DxShaderMgr__SetVConstant_82735CC0": (),
    "RndShaderMgr__UpdateCache": (),
    # TU5 pose blending and per-draw math. Keep all scene/bone data in
    # guest memory. Only the register set is local to a single invocation.
    "CharBones__ScaleAdd_823AC698": ("__savegprlr_28", "__restgprlr_28"),
    "CharBones__ScaleDown": (),
    "rb3_Multiply_8227DE10": (),
    "_Interp_Vector3": (),
    "RndXfmCache__CacheXfms": (),
    "CharCollide__GetRadius": (),
    "PackVector": (),
    "oggpack_read": (),
})
_DIGEST = {
    "CharBones__ScaleAdd_823AC698":"95c7693389e54ed39eac354d3a38f68cd5459bc2833129e05cd5dc365f3efd5f",
    "CharBones__ScaleDown":"b9ff326bbfe6a4dc35a4d14f3028f5e8170c748df75615048f5acc998fd15864",
    "CharCollide__GetRadius":"3428dabe301439d68e997da45f695967680c8c33e539ceff00e107fa11bccd8e",
    "PackVector":"272c185fcd2ef2daffc84c11bcbc56d643e6b338401237e824f56018d9394a3a",
    "RndXfmCache__CacheXfms":"983ddfaed52d05746214d2e4df12124453d681bc76b2dee4e1ea432318c75a19",
    "_Interp_Vector3":"8014477f421a1ee4936935f18de4a41b2e61995abc831e02fa0670d277362d96",
    "__restgprlr_28":"1f70b035751fe8cfae42b738c6a24a229f0fc19b4e2eb5daac71dc9b424e252a",
    "__savegprlr_28":"bf595c3341de42ed9f9b20f329e9ff45d253824259ec135da433bf6536bd98e5",
    "oggpack_read":"eddf00a1df273ff0739f719170f1c789a9aa39034592f9f66844d54733688a26",
    "rb3_Multiply_8227DE10":"7eb7c125928147f8429db9fbb7de9d80c658aa31a37cc7f29530d1fcf0723f22",
    "DxShaderMgr__SetPConstant_82735F00":"bf9a4efbca9af1eaa2b0bd2e33815250411ac29cf0d56096bc4e12bbb62afebc",
    "DxShaderMgr__SetVConstant_82735C68":"a0214052a1d1f41597532267c6c5aa47206a44da2c16f0e2e5501b046b78c22d",
    "DxShaderMgr__SetVConstant_82735CC0":"a17d62a8391829eef51666bbfd1abd07b7c0b1f203ad16916af17e86771f33e8",
    "RndShaderMgr__UpdateCache":"5e6f1e49bfa45dae3082d64157db668139889d54feaa1433187e21b571c450ec",
    "_Multiply_Matrix3":"94e87107e232bc31105cbf56581b3e70e92141d5d00a2085665678bbe5c351ba",
    "__restgprlr_26":"85580e35b8d880dd126b03acd39589cd76ba84ae1f56a2808c03dc65e4d803d9",
    "__restgprlr_27":"c3ba1aec2b085096db0ad50b2eabac4b3366ac86fdc369dd956db47303d8f6b2",
    "__savegprlr_26":"1f9656c3ad6fab2373e3116189d2f2a3576df2f385dbe9d4746962e3284d15c4",
    "__savegprlr_27":"c50315f4367149cfbef1c1ccffec75e055a6836c1b3d4145c1883a8414eea6ae",
    "decode_packed_entry_number":"c09995ca286f28b7ad1aab225d610ee18521beb8b46e58b4980a61084eb92bfa",
    "oggpack_adv":"6096fc6a2073140c49fd845a352b7aaed6c65e6ac46c7483bf482d31775785be",
    "oggpack_look":"f27d72da48a42f03075388dfd0af3021d486ec02e1e23f7010ff4fc1889df427",
    "rb3_Multiply_824EF508":"5ebc2ca16f2205492d092e211d9fa27b16eef3403d0375630eb5e63b46a379a1",
    "vorbis_book_decode":"9f64865ae2536147be6c248e476323144445d9435790204fe7e03850864dd544",
    "vorbis_book_decodev_add":"aa0fc95ea9a2c183f438323a6069dca55f7755e8607e34de055e6d01ae67c7cf",
    "__restgprlr_21":"35052948166754e757d8964692d17fb1dc15bda970af4e8ab6aeffb3b867b5f2",
    "_sin":"0ccd05db2fde20a66e1a5530d464f8618c6b85e06584739ad35898e77f085532",
    "FlangerEffect__Process":"bf57c9f0544b10f93d79e39d094097759cad8f6e4b5dda30cf6e9a7139d10f7e",
    "__savefpr_24":"cdce5357eaf032d80023414cc259fdba58fe46f03ce45e56f15c6fec002062a4",
    "__restfpr_24":"8bfd11c70c277f79674369b0f1c9512ac80216af1cc22d7716fe816fdf6a2e55",
    "__savegprlr_21":"e11d2a4ed2601e5b577f5be65e2a65afa2580062638aba28e4c04110dcad1099",
    "DelayEffect__Process":"0fe6060d8c4ee46c19f361df09863a3db0b2a797a43420155d5523efe19be047",
    "CompressionEffect__Process":"dd1f13f3daf4c267450fb6d162d04d2ca1c73a659b4907088f48c9a585ed6227",
    "__restfpr_21":"24b9b18e6919d526f26083b4f82fde70063827e8478be68ed51f434926b85c19",
    "__savegprlr_29":"17e278537ac183dccf5ee49666efe4eea1b6c3b5442d39ab695105f1ea772b60",
    "EQEffect__Process":"954eb924268f41a4f4c0739fc5a73aea8276ac0d4d4f09ce58c92613541f6a00",
    "__restgprlr_29":"08400f69f3919aed5c51fc5ed7c0b1bc9fe3bd554b33ae921a37c9fe89097aac",
    "__savefpr_21":"8b27b326ca666525578952e0c9068e2e0be079a72dfa0575ba740db8033c37c2",
}
_DEFINITION = re.compile(r"^DEFINE_REX_FUNC\((" + "|".join(_DIGEST) + r")\) \{", re.M)
_CALL = re.compile(r"\b(\w+)\(ctx, base\);")
_FIELD = re.compile(r"\bctx\.(\w+)")


def collect(text, definitions, locations=None, index=0):
    """Call once per unmodified generated partition, sharing one dictionary."""
    for m in _DEFINITION.finditer(text):
        name = m[1]
        end = text.find("\n}", m.end())
        body = text[m.start():end+2] if end>=0 else ""
        if name in definitions or hashlib.sha256(body.encode()).hexdigest()!=_DIGEST[name]:
            definitions[name] = None
        else:
            definitions[name] = body
            if locations is not None and name in _GROUPS:
                locations[name] = index


def expand(name, definitions):
    """Return a generated caller replacement or None for an unknown revision."""
    if name not in _GROUPS:
        return None
    helpers = _GROUPS[name]
    symbols = (*helpers, name)
    if not all(definitions.get(s) for s in symbols):
        return None
    # Close the call graph in dependency order. Every call from a verified
    # function must name an earlier helper. Exclude cycles and dead helpers.
    reached = {name}
    for index in reversed(range(len(symbols))):
        symbol = symbols[index]
        if symbol not in reached:
            return None
        calls = set(_CALL.findall(definitions[symbol]))
        if "ppc_trap(" in definitions[symbol] or not calls.issubset(symbols[:index]):
            return None
        reached.update(calls)
    if reached != set(symbols):
        return None
    fields = sorted(set(_FIELD.findall("\n".join(definitions[s] for s in symbols))))
    # The desktop tracing harness has a typed PPCContext callback in the
    # prologue. Preserve that original, including every function trace.
    enabled = ("#if (defined(__SWITCH2__) || defined(BAND3_NX2_REG_TEST)) && "
               "!defined(REXGLUE_PROFILE_GUEST_FUNCTIONS) && !defined(BAND3_NX2_REG_OFF)")
    lines = [enabled, "namespace nx2reg_"+name+" {", "struct Registers {"]
    lines.extend("    decltype(PPCContext::"+f+") "+f+";" for f in fields)
    lines.append("};")
    for index, s in enumerate(symbols):
        body = _CALL.sub(lambda m:"step"+str(helpers.index(m[1]))+"(ctx, base);",
                         definitions[s].split("{",1)[1])
        lines.append(f"[[gnu::always_inline]] static inline void step{index}(Registers& ctx, uint8_t* base) {{" + body)
    lines += ["}", "#endif", f"DEFINE_REX_FUNC({name}) {{", enabled,
              f"    nx2reg_{name}::Registers state{{"+", ".join("ctx."+f for f in fields)+"};",
              f"    nx2reg_{name}::step{len(helpers)}(state,base);"]
    lines.extend(f"    ctx.{f}=state.{f};" for f in fields)
    lines += ["#else", definitions[name].split("{",1)[1][:-1], "#endif", "}"]
    return "\n".join(lines)


def apply(files, alternative, definitions, locations):
    """Run after the regular hooks. Replace only the private compiler input.

    The hook pass might already have turned the function into an __imp__
    definition. Keep either header and reject any unrelated changes.
    """
    changed = []
    for name, index in locations.items():
        replacement = expand(name, definitions)
        if replacement is None:
            continue
        path = Path(files[index])
        text = path.read_text(encoding="utf8")
        old = definitions[name]
        if old not in text:
            original = f"DEFINE_REX_FUNC({name})"
            entry = f"REX_EXTERN(__imp__{name})"
            old = old.replace(original,entry,1)
            replacement = replacement.replace(original,entry,1)
        if text.count(old) != 1:
            continue
        target = Path(alternative) / "dsp" / path.name
        target.parent.mkdir(parents=True, exist_ok=True)
        target.write_text(text.replace(old,replacement),encoding="utf8")
        files[index] = target
        changed.append(name)
    return changed
