This directory contains the C implementation of Żmij by Victor Zverovich.

Upstream: https://github.com/vitaut/zmij
Revision: fd4feed3b2d03e0bf08036433420ab90ff0ec019

This copy uses the MIT license reproduced in LICENSE. `zmij-c.h` is unchanged.
Ruby obtains shortest digits in ../../float_zmij.c and formats Float#to_s
in numeric.c. The precision adapter is in ../../float_dtoa.c.

The MSVC 64-bit bit-scan intrinsic is limited to x64 and ARM64; 32-bit
targets use the existing portable fallback.
