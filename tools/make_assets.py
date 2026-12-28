"""A data/*.vlw betűkből és az icons_wt32.h ikonjaiból LVGL-adatokat készít.
Futtatás a repó gyökeréből:  python tools/make_assets.py"""
import re, struct

OUT = 'Thermostat_display_lvgl/ui_assets.c'
BIG = '-.0123456789C°'           # a 170-es betűből csak ennyi kell
ICONS = ['thermometer', 'settings', 'info', 'arrow_down', 'arrow_up', 'check', 'cancel']

def load_vlw(path):
    d = open(path, 'rb').read()
    n, _, _, _, asc, desc = struct.unpack('>6i', d[:24])
    glyphs, pos, max_desc = {}, 24 + 28 * n, desc
    for i in range(n):
        code, h, w, adv, dy, dx, _ = struct.unpack('>7i', d[24 + 28 * i:52 + 28 * i])
        glyphs[code] = (h, w, adv, dy, dx, d[pos:pos + w * h])
        pos += w * h
        if 0x20 < code < 0xA0 and code != 0x7F or code > 0xFF:   # mint a TFT_eSPI-ben
            max_desc = max(max_desc, h - dy)
    return glyphs, asc, desc, max_desc

def load_xbm(name, text=None):
    text = text or open('icons_wt32.h', encoding='utf-8').read()
    w = int(re.search(rf'#define {name}_width (\d+)', text)[1])
    h = int(re.search(rf'#define {name}_height (\d+)', text)[1])
    body = re.search(rf'{name}_bits\[\] PROGMEM = \{{(.*?)\}}', text, re.S)[1]
    b = [int(x, 16) for x in re.findall(r'0[xX][0-9a-fA-F]+', body)]
    bw = (w + 7) // 8
    assert len(b) >= bw * h, name
    return w, h, bytes(255 if b[y * bw + x // 8] >> (x & 7) & 1 else 0 for y in range(h) for x in range(w))

def carr(data):
    return ',\n'.join(','.join(str(v) for v in data[i:i + 32]) for i in range(0, len(data), 32))

def font_c(name, path, chars=None):
    glyphs, asc, desc, max_desc = load_vlw(path)
    codes = sorted(c for c in glyphs if chars is None or chr(c) in chars)
    space = (asc + desc) * 2 // 7
    top = max(0, max(glyphs[c][3] for c in codes) - asc)   # ennyivel lóg a fokjel a sor fölé; az LVGL levágná, ezért magasabb a sor
    bitmap, dsc = b'', ['{0}']
    for code in [0x20] + codes:
        h, w, adv, dy, dx, px = glyphs[code] if code != 0x20 else (0, 0, space, 0, 0, b'')
        dsc.append(f'{{.bitmap_index={len(bitmap)},.adv_w={adv * 16},.box_w={w},.box_h={h},.ofs_x={dx},.ofs_y={dy - h}}}')
        bitmap += px
    codes = [0x20] + codes
    return f'''
static const uint8_t {name}_bitmap[] = {{
{carr(bitmap)}
}};
static const lv_font_fmt_txt_glyph_dsc_t {name}_glyphs[] = {{
{(","+chr(10)).join(dsc)}
}};
static const uint16_t {name}_codes[] = {{{",".join(str(c - 0x20) for c in codes)}}};
static const lv_font_fmt_txt_cmap_t {name}_cmap[] = {{{{
  .range_start = 32, .range_length = {codes[-1] - 0x20 + 1}, .glyph_id_start = 1,
  .unicode_list = {name}_codes, .glyph_id_ofs_list = NULL, .list_length = {len(codes)},
  .type = LV_FONT_FMT_TXT_CMAP_SPARSE_TINY}}}};
static const lv_font_fmt_txt_dsc_t {name}_dsc = {{
  .glyph_bitmap = {name}_bitmap, .glyph_dsc = {name}_glyphs, .cmaps = {name}_cmap,
  .cmap_num = 1, .bpp = 8, .bitmap_format = LV_FONT_FMT_TXT_PLAIN}};
const lv_font_t {name} = {{
  .get_glyph_dsc = lv_font_get_glyph_dsc_fmt_txt, .get_glyph_bitmap = lv_font_get_bitmap_fmt_txt,
  .line_height = {top + asc + max_desc}, .base_line = {max_desc}, .dsc = &{name}_dsc}};
const int {name}_top = {top};
'''

def main():
    out = '// Generált fájl: tools/make_assets.py\n#include "ui_assets.h"\n'
    out += font_c('font_30', 'data/Logisoso30.vlw')
    out += font_c('font_50', 'data/Logisoso50.vlw')
    out += font_c('font_170', 'data/Logisoso170.vlw', BIG)
    for n in ICONS:
        w, h, a = load_xbm(n)
        out += f'''
static const uint8_t {n}_map[] = {{
{carr(a)}
}};
const lv_image_dsc_t img_{n} = {{
  .header = {{.magic = LV_IMAGE_HEADER_MAGIC, .cf = LV_COLOR_FORMAT_A8, .w = {w}, .h = {h}, .stride = {w}}},
  .data_size = sizeof({n}_map), .data = {n}_map}};
'''
    open(OUT, 'w', encoding='utf-8', newline='\n').write(out)

if __name__ == '__main__':
    main()
