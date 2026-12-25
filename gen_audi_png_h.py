with open('audi_interlocked.png', 'rb') as f:
    data = f.read()

out = []
out.append("/**")
out.append(" * Raw PNG bytes for SPIFFS storage (/spiffs/audi_logo.png)")
out.append(" */")
out.append("#ifndef AUDI_LOGO_PNG_H")
out.append("#define AUDI_LOGO_PNG_H")
out.append("")
out.append(f"static const size_t audi_logo_png_len = {len(data)};")
out.append("static const uint8_t audi_logo_png_bytes[] = {")

for i in range(0, len(data), 16):
    chunk = data[i:i+16]
    out.append("    " + ", ".join(f"0x{b:02x}" for b in chunk) + ",")

out.append("};")
out.append("")
out.append("#endif // AUDI_LOGO_PNG_H")

with open('main/audi_logo_png.h', 'w') as f:
    f.write('\n'.join(out))

print("Generated main/audi_logo_png.h successfully.")

