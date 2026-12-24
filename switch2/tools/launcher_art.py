#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Draws the launcher's picture, its logo and the NRO icon. All of it is original
art, made here: a guitar neck modelled below and rendered with Blender, and
lettering set in Archivo.

    pip install bpy numpy opencv-python-headless cairocffi fonttools Pillow
    python3 switch2/tools/launcher_art.py --renders build/art   # writes switch2/assets

The renders take about ten minutes and are reused when they exist.
"""
import argparse
import math
from pathlib import Path

import cairocffi as cairo
import cv2
import numpy as np
from fontTools.pens.basePen import BasePen
from fontTools.ttLib import TTFont

HERE = Path(__file__).resolve().parents[1] / "assets"
PAPER = (.957, .941, .910)
FLOOR = np.array([11, 11, 12], np.float32)     # the launcher's page color, BGR


def neck(which, out, W=1280, H=720, SPP=160):
    """One render. "base" and "sweep" have the studio lights in two places and
    no fret lit, "0" to "4" only the light in one fret."""
    import bpy
    from mathutils import Vector, Quaternion
    bpy.ops.wm.read_factory_settings(use_empty=True)
    S=bpy.context.scene;S.render.engine='CYCLES';S.cycles.device='CPU'
    C=bpy.context.collection
    def lin(h):
        c=[int(h[i:i+2],16)/255 for i in(0,2,4)]
        return [x/12.92 if x<=.04045 else ((x+.055)/1.055)**2.4 for x in c]+[1]
    def mat(name):
        m=bpy.data.materials.new(name);m.use_nodes=True;n=m.node_tree
        return m,n,n.nodes['Principled BSDF']
    def obj(name,verts,faces,m,smooth=False):
        me=bpy.data.meshes.new(name);me.from_pydata(verts,[],faces);me.update()
        o=bpy.data.objects.new(name,me);C.objects.link(o);me.materials.append(m)
        if smooth:
            for p in me.polygons:p.use_smooth=True
        return o
    # units: centimetres. x runs along the neck toward the nut, y across, z up.
    scale=64.8
    def fret(n):return scale-scale/2**(n/12)     # distance from the nut
    def half(x):                                  # half width of the board
        return 2.15+(2.9-2.15)*(x/48)
    R=25.                                         # board radius
    def top(y):return math.sqrt(R*R-y*y)-R
    # wood
    wood,n,b=mat('wood')
    tc=n.nodes.new('ShaderNodeTexCoord');mp=n.nodes.new('ShaderNodeMapping');mp.inputs['Scale'].default_value=(.12,3.2,3.2)
    no=n.nodes.new('ShaderNodeTexNoise');no.inputs['Scale'].default_value=2.2;no.inputs['Detail'].default_value=9;no.inputs['Roughness'].default_value=.62
    ra=n.nodes.new('ShaderNodeValToRGB');ra.color_ramp.elements[0].position=.32;ra.color_ramp.elements[0].color=(.014,.006,.0035,1);ra.color_ramp.elements[1].position=.72;ra.color_ramp.elements[1].color=(.16,.066,.032,1)
    L=n.links.new
    L(tc.outputs['Object'],mp.inputs['Vector']);L(mp.outputs['Vector'],no.inputs['Vector']);L(no.outputs['Fac'],ra.inputs['Fac']);L(ra.outputs['Color'],b.inputs['Base Color'])
    mp2=n.nodes.new('ShaderNodeMapping');mp2.inputs['Scale'].default_value=(.6,14,14);no2=n.nodes.new('ShaderNodeTexNoise');no2.inputs['Scale'].default_value=2.;no2.inputs['Detail'].default_value=5
    bu=n.nodes.new('ShaderNodeBump');bu.inputs['Strength'].default_value=.22;bu.inputs['Distance'].default_value=.02
    L(tc.outputs['Object'],mp2.inputs['Vector']);L(mp2.outputs['Vector'],no2.inputs['Vector']);L(no2.outputs['Fac'],bu.inputs['Height']);L(bu.outputs['Normal'],b.inputs['Normal'])
    b.inputs['Roughness'].default_value=.5
    steel,n,b=mat('fret');b.inputs['Metallic'].default_value=1;b.inputs['Base Color'].default_value=(.72,.71,.69,1);b.inputs['Roughness'].default_value=.16
    wire,n,b=mat('string');b.inputs['Metallic'].default_value=1;b.inputs['Base Color'].default_value=(.78,.74,.68,1);b.inputs['Roughness'].default_value=.24
    bind,n,b=mat('binding');b.inputs['Base Color'].default_value=(.42,.36,.26,1);b.inputs['Roughness'].default_value=.35
    back,n,b=mat('neck');b.inputs['Base Color'].default_value=(.012,.010,.012,1);b.inputs['Roughness'].default_value=.12;b.inputs['Coat Weight'].default_value=1
    # board: a strip mesh with the radius
    xs=[0+.5*i for i in range(0,105)];N=28
    v=[];f=[]
    for x in xs:
        h=half(x)-.12
        for j in range(N+1):
            y=-h+2*h*j/N;v.append((x,y,top(y)))
    for i in range(len(xs)-1):
        for j in range(N):
            a=i*(N+1)+j;f.append((a,a+N+1,a+N+2,a+1))
    obj('board',v,f,wood,True)
    for s in(-1,1):   # binding and side
        v=[];f=[]
        prof=[(-.12,.0),(-.03,-.01),(0,-.05),(0,-.6)]
        for x in xs:
            for dy,dz in prof:
                y=half(x)+dy;v.append((x,s*y,top(y)+dz))
        k=len(prof)
        for i in range(len(xs)-1):
            for j in range(k-1):
                a=i*k+j;q=(a,a+k,a+k+1,a+1);f.append(q if s<0 else q[::-1])
        obj('bind',v,f,bind,True)
        v=[];f=[];M=14
        for x in xs:
            for j in range(M+1):
                t=math.pi/2*j/M;y=half(x)*math.cos(t);v.append((x,s*y,-.6-top(0)-1.6*math.sin(t)))
        for i in range(len(xs)-1):
            for j in range(M):
                a=i*(M+1)+j;f.append((a,a+M+1,a+M+2,a+1))
        obj('back',v,f,back,True)
    # frets: half round wire across the board
    for k in range(1,23):
        x=fret(k);h=half(x)-.03;v=[];f=[];K=10;J=24
        for j in range(J+1):
            y=-h+2*h*j/J;e=min(1,(h-abs(y))/.10+.25)
            for i in range(K+1):
                t=math.pi*i/K;v.append((x+.125*math.cos(t),y,top(y)+.115*math.sin(t)*e-.005))
        for j in range(J):
            for i in range(K):
                a=j*(K+1)+i;f.append((a,a+K+1,a+K+2,a+1))
        obj('fret',v,f,steel,True)
    # strings: a wound string is a tube whose radius goes up and down
    gauge=[.0586,.0457,.033,.0216,.0165,.0127]
    for s,g in enumerate(gauge):
        rad=g;wound=s<3
        ya=lambda x:(-1+2*s/5)*(half(x)-.42)
        zz=lambda x:top(ya(x))+.115+.05+.0032*x+rad
        v=[];f=[];K=14
        x0,x1=0.,52.
        st=.035 if wound else 1.
        X=[x0+st*i for i in range(int((x1-x0)/st)+1)]
        for q,x in enumerate(X):
            r=rad*(1.0 if (q%2) else .86) if wound else rad
            for j in range(K):
                t=2*math.pi*j/K;v.append((x,ya(x)+r*math.cos(t),zz(x)+r*math.sin(t)))
        for i in range(len(X)-1):
            for j in range(K):
                a=i*K+j;c=i*K+(j+1)%K;f.append((a,c,c+K,a+K))
        obj('string',v,f,wire,True)
    # lights in the board
    EM=1.7
    cols=['16d23a','ff1420','ffab00','0a5cff','ff5a00'];lit=(8,10,12,14,16)
    for i,k in enumerate(lit):
        x=(fret(k)+fret(k-1))/2
        m,n,b=mat('dot%d'%i);b.inputs['Base Color'].default_value=(.10,.10,.10,1);b.inputs['Roughness'].default_value=.25
        on=which==str(i)
        b.inputs['Emission Color'].default_value=lin(cols[i]);b.inputs['Emission Strength'].default_value=EM if on else 0
        r=.30;K=48;v=[(x,0,top(0)+.012)]+[(x+r*math.cos(2*math.pi*j/K),r*math.sin(2*math.pi*j/K),top(r*math.sin(2*math.pi*j/K))+.010) for j in range(K)]
        obj('dot',v,[(0,1+j,1+(j+1)%K) for j in range(K)],m)
    def area(loc,to,size,power,col,sy=None):
        if which not in('base','sweep'):return
        l=bpy.data.lights.new('l','AREA');l.energy=power;l.color=col;l.size=size
        if sy:l.shape='RECTANGLE';l.size_y=sy
        o=bpy.data.objects.new('l',l);C.objects.link(o);o.location=loc
        o.rotation_euler=(Vector(to)-Vector(loc)).to_track_quat('-Z','Y').to_euler()
    cam=bpy.data.cameras.new('c');co=bpy.data.objects.new('c',cam);C.objects.link(co);S.camera=co
    co.location=(48.5,1.2,6.4);aim=Vector((30,.1,-.9))
    q=(aim-co.location).to_track_quat('-Z','Y')
    co.rotation_euler=(q@Quaternion((0,0,1),math.radians(9))).to_euler()
    cam.lens=45;cam.sensor_width=36;cam.shift_x,cam.shift_y=-.36,-.06
    cam.dof.use_dof=True;cam.dof.focus_distance=(Vector((35,0,0))-co.location).length;cam.dof.aperture_fstop=.75
    S.unit_settings.scale_length=.01
    sw=which=='sweep'
    area((30,-14,7) if sw else (8,-13,7),(33,0,0),8,1500,(.62,.76,1),3)
    area((20,15,10) if sw else (34,15,10),(35,0,0),3,1500,(1,.78,.55),16)
    area((-12,3,6),(24,0,0),9,1300,(.85,.90,1),2)
    area((62,-4,14),(38,0,0),12,500,(.8,.86,1),12)
    w=bpy.data.worlds.new('w');S.world=w;w.use_nodes=True;w.node_tree.nodes['Background'].inputs[0].default_value=(0,0,0,1)
    S.render.resolution_x=W;S.render.resolution_y=H;S.render.resolution_percentage=100
    S.cycles.samples=SPP;S.cycles.use_denoising=True;S.cycles.denoiser='OPENIMAGEDENOISE';S.cycles.max_bounces=6
    S.view_settings.view_transform='Standard'
    S.render.image_settings.file_format='OPEN_EXR';S.render.image_settings.color_depth='32'
    S.render.filepath=str(out);bpy.ops.render.render(write_still=True)


def load(path):
    import bpy
    i = bpy.data.images.load(str(path))
    i.colorspace_settings.name = "Non-Color"
    w, h = i.size
    a = np.empty(w * h * 4, np.float32)
    i.pixels.foreach_get(a)
    return a.reshape(h, w, 4)[::-1, :, 2::-1]


def tone(x):
    """Glow around bright spots, a film curve, then sRGB from 0 to 255."""
    h, w = x.shape[:2]
    small = cv2.resize(np.minimum(x, 12), (w // 4, h // 4), interpolation=cv2.INTER_AREA)
    glow = sum(cv2.GaussianBlur(small, (0, 0), r * w / 1280) for r in (3, 9, 26)) / 3
    x = np.maximum(x + cv2.resize(glow, (w, h), interpolation=cv2.INTER_CUBIC) * .10, 0)
    y = np.clip(x * (2.51 * x + .03) / (x * (2.43 * x + .59) + .14), 0, 1)
    return 255 * np.where(y <= .0031308, y * 12.92, 1.055 * y ** (1 / 2.4) - .055)


class Outline(BasePen):
    def __init__(self, glyphs, ctx):
        super().__init__(glyphs)
        self.ctx = ctx

    def _moveTo(self, p): self.ctx.move_to(*p)
    def _lineTo(self, p): self.ctx.line_to(*p)
    def _curveToOne(self, a, b, c): self.ctx.curve_to(*a, *b, *c)
    def _closePath(self): self.ctx.close_path()


def logo(height):
    """ROCK over BAND, and a III as tall as both."""
    font = TTFont(HERE / "font/Archivo-Title.ttf")
    glyphs, names = font.getGlyphSet(), font.getBestCmap()
    em, cap = font["head"].unitsPerEm, font["OS/2"].sCapHeight
    gap = .16                                   # between the lines, in capitals
    size = height / (2 + gap)                   # one capital
    k = size / cap
    surface = cairo.ImageSurface(cairo.FORMAT_ARGB32, height * 4, height)
    ctx = cairo.Context(surface)
    ctx.set_source_rgb(*PAPER)

    def word(text, y, width=None):
        ink = sum(glyphs[names[ord(c)]].width for c in text) * k
        extra = 0 if width is None else (width - ink) / (len(text) - 1)
        x = 0
        for c in text:
            g = glyphs[names[ord(c)]]
            ctx.save()
            ctx.translate(x, y)
            ctx.scale(k, -k)
            g.draw(Outline(glyphs, ctx))
            ctx.restore()
            ctx.fill()
            x += g.width * k + extra
        return x - extra

    wide = word("ROCK", size)
    word("BAND", height, wide)
    bar = size * .235
    x = wide + bar * .9
    for _ in range(3):
        ctx.rectangle(x, 0, bar, height)
        ctx.fill()
        x += bar * 1.72
    a = np.frombuffer(bytes(surface.get_data()), np.uint8).reshape(height, -1, 4)
    cover = a[..., 3]
    out = np.zeros_like(a)
    out[..., :3] = np.round(np.array(PAPER[::-1]) * 255)
    out[..., 3] = cover
    columns = np.flatnonzero(cover.any(0))
    return out[:, columns[0]:columns[-1] + 1]


def over(picture, art, x, y):
    h, w = art.shape[:2]
    a = art[..., 3:].astype(np.float32) / 255
    part = picture[y:y + h, x:x + w]
    part[:] = part * (1 - a) + art[..., :3] * a


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--renders", type=Path, required=True)
    parser.add_argument("--out", type=Path, default=HERE)
    args = parser.parse_args()
    args.renders.mkdir(parents=True, exist_ok=True)
    args.out.mkdir(parents=True, exist_ok=True)

    def light(which):
        path = args.renders / f"{which}.exr"
        if not path.is_file():
            neck(which, path.resolve())
        return load(path)

    def save(name, picture, quality=92):
        path = args.out / name
        cv2.imwrite(str(path), np.clip(picture + .5, 0, 255).astype(np.uint8) if picture.ndim == 3 and picture.shape[2] == 3 else picture,
                    [cv2.IMWRITE_JPEG_QUALITY, quality, cv2.IMWRITE_JPEG_SAMPLING_FACTOR, cv2.IMWRITE_JPEG_SAMPLING_FACTOR_444]
                    if name.endswith("jpg") else [])
        print(name, path.stat().st_size, picture.shape[1::-1])

    base = light("base")
    dark = tone(base)
    save("stage_a.jpg", np.maximum(dark, FLOOR))
    save("stage_b.jpg", np.maximum(tone(light("sweep")), FLOOR))
    for i in range(5):                          # what one lit fret adds
        more = np.maximum(tone(base + light(str(i))) - dark, 0)
        ys, xs = np.nonzero(more.max(2) > 1.5)
        x, y = xs.min() & ~7, ys.min() & ~7
        w, h = xs.max() + 1 - x, ys.max() + 1 - y
        save(f"fret_{i}.jpg", more[y:y + h, x:x + w])
        print(f"    launcher_art.cpp: fretAt[{i}] = {{{x},{y}}}")
    save("logo.png", logo(150))
    everything = np.maximum(tone(base + sum(light(str(i)) for i in range(5))), FLOOR)
    icon = everything[:, 470:1190].astype(np.float32)
    over(icon, logo(170), 40, 44)
    save("icon.jpg", cv2.resize(icon, (256, 256), interpolation=cv2.INTER_AREA), 95)


if __name__ == "__main__":
    main()
