# SPDX-License-Identifier: GPL-2.0-only
"""Coordinate TU5 music buffering edits. Keep unrecognized readers untouched."""
import hashlib


SIGNATURES = {
    "VorbisReader__DoFileRead": "163ae45d6378cf80cd79c6d76ab27e4c56747c66248e83ab35d217fec7659c57",
    "VorbisReader__Poll": "f036170717c48711da47d2b69074e7cf363ae4736fde5468df795f687b0a09bb",
    "VorbisReader__DecodeThreadPoll": "ac77761951a7b08a1d31d8d442cb03bc27b5114ba9949f2d7547ea45a04be40c",
    "anon__DecodeThreadEntry": "abf328438a1da73a7f5cf38c35792fd554aa7bbd5d5073871f18b2a3edc9b6a5",
    "StandardStream__ConsumeData": "57de7f5037c5853766a8c908e558e8625c8e29ae93d2c3cd781fb808db3ebfa0",
}


def collect(text, found, index):
    for name in SIGNATURES:
        marker = "DEFINE_REX_FUNC(" + name + ") {"
        begin = text.find(marker)
        if begin >= 0:
            if name in found or text.count(marker) != 1:
                raise ValueError("Duplicate music function " + name)
            found[name] = (index, text[begin:text.index("\n}", begin)])


def edit(name, body):
    def once(old, new):
        nonlocal body
        if body.count(old) != 1:
            raise ValueError("Unexpected music instruction in " + name)
        body = body.replace(old, new)

    if name == "VorbisReader__DoFileRead":
        # The Ogg buffer request and the subsequent file read must use
        # exactly the same byte count. Keep the single in-flight read,
        # EOF handling and every original completion check intact.
        once("REX_FUNC_PROLOGUE();", "REX_FUNC_PROLOGUE();\n\tunsigned nx2ReadBytes;")
        once("ctx.r4.s64 = 16384;", "ctx.r4.s64 = nx2ReadBytes = nx2_music_read_bytes(base,ctx.r31.u32);")
        once("ctx.r5.s64 = 16384;", "ctx.r5.s64 = nx2ReadBytes;")
        return 'extern "C" unsigned nx2_music_read_bytes(unsigned char*,unsigned int) noexcept;\n' + body
    if name == "VorbisReader__Poll":
        # The game allocates each channel. Keep its per-call copy limit
        # and allow additional calls only after full successful transfers.
        once("ctx.r4.s64 = 4096;", "ctx.r4.s64 = nx2_music_capacity(base,ctx.r30.u32,false);")
        once("ctx.cr6.compare<int32_t>(ctx.r28.s32, 2048, ctx.xer);",
             "ctx.cr6.compare<int32_t>(ctx.r28.s32, nx2_music_limit(base,ctx.r30.u32,ctx.r28.s32), ctx.xer);")
        return ('extern "C" int nx2_music_capacity(unsigned char*,unsigned int,bool) noexcept;\n'
                'extern "C" int nx2_music_limit(unsigned char*,unsigned int,int) noexcept;\n' + body)
    if name == "VorbisReader__DecodeThreadPoll":
        # Keep both the carry bit and subtraction of subfic in agreement.
        # A nested scope lets generated branches jump past this temporary.
        once("ctx.xer.ca = ctx.r25.u32 <= 4096;\n\tctx.r10.u64 = static_cast<uint64_t>(4096) - ctx.r25.u64;",
             "{ const unsigned cap = nx2_music_capacity(base,ctx.r30.u32,true);\n"
             "\t  ctx.xer.ca = ctx.r25.u32 <= cap;\n"
             "\t  ctx.r10.u64 = static_cast<uint64_t>(cap) - ctx.r25.u64; }")
        return 'extern "C" int nx2_music_capacity(unsigned char*,unsigned int,bool) noexcept;\n' + body
    if name == "anon__DecodeThreadEntry":
        call = "ctx.lr = 0x82BB4164;\n\tVorbisReader__DecodeThreadPoll(ctx, base);"
        once(call, call + "\n\tband3_decoder_checkpoint();")
        return 'extern "C" void band3_decoder_checkpoint();\n' + body
    # The receiver is checked for compatibility only.
    return body


def apply(files, alternative, found):
    if {name: hashlib.sha256(body.encode()).hexdigest() for name, (_, body) in found.items()} != SIGNATURES:
        return False
    changed = {}
    for name, (index, body) in found.items():
        if name == "StandardStream__ConsumeData":
            continue
        if index not in changed:
            changed[index] = files[index].read_text(encoding="utf8")
        if changed[index].count(body) != 1:
            raise ValueError("Overlapping music edit in " + name)
        changed[index] = changed[index].replace(body, edit(name, body))
    for i, text in changed.items():
        files[i] = alternative / files[i].name
        files[i].write_text(text, encoding="utf8")
    return True
