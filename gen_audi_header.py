from PIL import Image

im = Image.open('audi_interlocked.png').convert('L')
w, h = im.size
pixels = list(im.getdata())

out = []
out.append('/**')
out.append(' * Audi Rings Logo Asset for LVGL v9 (A8 format, 180x60)')
out.append(' */')
out.append('#ifndef AUDI_LOGO_IMG_H')
out.append('#define AUDI_LOGO_IMG_H')
out.append('')
out.append('#include "lvgl.h"')
out.append('')
out.append(f'static const uint8_t audi_logo_map[{w * h}] = {{')

for y in range(h):
    row_bytes = [f'0x{pixels[y * w + x]:02x}' for x in range(w)]
    out.append('    ' + ', '.join(row_bytes) + ',')

out.append('};')
out.append('')
out.append('static const lv_image_dsc_t audi_logo_img_dsc = {')
out.append('    .header = {')
out.append('        .magic = LV_IMAGE_HEADER_MAGIC,')
out.append('        .cf = LV_COLOR_FORMAT_A8,')
out.append('        .flags = 0,')
out.append(f'        .w = {w},')
out.append(f'        .h = {h},')
out.append(f'        .stride = {w},')
out.append('        .reserved_2 = 0')
out.append('    },')
out.append(f'    .data_size = sizeof(audi_logo_map),')
out.append('    .data = audi_logo_map,')
out.append('    .reserved = NULL,')
out.append('    .reserved_2 = NULL,')
out.append('};')
out.append('')
out.append('#endif // AUDI_LOGO_IMG_H')
out.append('')

with open('main/audi_logo_img.h', 'w') as f:
    f.write('\n'.join(out))

print('Generated main/audi_logo_img.h successfully.')

