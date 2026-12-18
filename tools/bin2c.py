#!/usr/bin/env python3
"""bin2c.py <input> <symbol> [--nul]  ->  C source with const array + size on stdout.
--nul appends a 0 byte (counted in the size), as mbedTLS wants for PEM text."""
import sys
data = open(sys.argv[1], "rb").read()
sym = sys.argv[2]
if "--nul" in sys.argv[3:]:
    data += b"\0"
print(f"/* generated from {sys.argv[1]} */")
print(f"const unsigned char {sym}[{len(data)}] __attribute__((aligned(16))) = {{")
for i in range(0, len(data), 16):
    print("  " + ",".join(f"0x{b:02x}" for b in data[i:i+16]) + ",")
print("};")
print(f"const unsigned long {sym}_size = {len(data)};")
