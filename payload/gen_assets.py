#!/usr/bin/env python3
"""Embed web/index.html into assets.h so the payload is a single file."""
import sys
src, dst = sys.argv[1], sys.argv[2]
data = open(src, "rb").read()
with open(dst, "w") as f:
    f.write("/* generated from web/index.html by gen_assets.py: do not edit */\n")
    f.write("static const unsigned char index_html[] = {\n")
    for i in range(0, len(data), 20):
        f.write("  " + ",".join(str(b) for b in data[i:i + 20]) + ",\n")
    f.write("};\nstatic const unsigned int index_html_len = %d;\n" % len(data))
