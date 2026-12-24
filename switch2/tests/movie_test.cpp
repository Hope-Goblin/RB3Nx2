// SPDX-License-Identifier: GPL-2.0-only
#include "guest/movie.h"
#include <cassert>
#include <cstdio>

using namespace band3;
int main() {
    render::DrawItem d{};
    d.rect_shader = render::kMovieShader;
    render::Texture cr{}, cb{};
    assert(!nx2::DecodeMovie(d, cr, cb));
    auto y = std::make_shared<render::Texture>();
    y->width = cr.width = cb.width = 3;
    y->height = cr.height = cb.height = 1;
    d.tex = y;
    // Red, green and blue, with nonzero unused channels.
    y->rgba = {0xffff0051, 145, 41};
    cr.rgba = {240, 34, 110};
    cb.rgba = {90, 54, 240};
    assert(nx2::DecodeMovie(d, cr, cb));
    assert(d.rect_shader == 6 && d.tex != y && y->rgba[0] == 0xffff0051);
    assert(d.tex->format == 6 && d.tex->width == 3 && d.tex->height == 1);
    assert((d.tex->rgba == std::vector<std::uint32_t>{0xff0000ff, 0xff02ff01, 0xffff0001}));
    assert(!nx2::DecodeMovie(d, cr, cb)); // Already converted.

    d.rect_shader = render::kMovieShader;
    d.tex = y;
    y->width = y->height = 4;
    y->rgba.assign(16, 128);
    cr.width = cr.height = cb.width = cb.height = 2;
    cr.rgba = {64, 192, 192, 64};
    cb.rgba.assign(4, 128);
    assert(nx2::DecodeMovie(d, cr, cb));
    assert(d.tex->rgba[0] == 0xff83b61d && d.tex->rgba[3] == 0xff834ee9);
    assert(d.tex->rgba[1] == 0xff839c50 && d.tex->rgba[4] == 0xff839c50);
    assert(d.tex->rgba[14] == 0xff839c50 && d.tex->rgba[15] == 0xff83b61d);

    d.rect_shader = render::kMovieShader;
    d.tex = y;
    cb.rgba.pop_back();
    assert(!nx2::DecodeMovie(d, cr, cb));
    cb.rgba.push_back(128);
    cr.width = 4;
    cr.height = 1;
    assert(!nx2::DecodeMovie(d, cr, cb));
    cr = cb;
    y->width = 0x40000004;
    assert(!nx2::DecodeMovie(d, cr, cb));
    assert(d.tex == y && render::IsMovie(d));
    std::puts("movie conversion passed");
}
