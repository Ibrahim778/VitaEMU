# Third-party notices

## sceutils

The PUP, SCE container (SPKG, SRVK, SELF), SLB2 and key-file handling in `src/firmware`
is ported from sceutils, https://github.com/TeamMolecule/sceutils.

```
The MIT License (MIT)

Copyright (c) 2018 molecule

Permission is hereby granted, free of charge, to any person obtaining a copy
of this software and associated documentation files (the "Software"), to deal
in the Software without restriction, including without limitation the rights
to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
copies of the Software, and to permit persons to whom the Software is
furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in all
copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
SOFTWARE.
```

## mepulator

The instruction bit patterns, and most instruction bodies, in `src/cpu/mep/mep_insn.inc`
are ported from `src/insn.in` of mepulator, https://github.com/ProximaV/mepulator
(a fork of Ilya Zhuravlev's project).

```
MIT License

Copyright (c) 2018 Ilya Zhuravlev

Permission is hereby granted, free of charge, to any person obtaining a copy
of this software and associated documentation files (the "Software"), to deal
in the Software without restriction, including without limitation the rights
to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
copies of the Software, and to permit persons to whom the Software is
furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in all
copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
SOFTWARE.
```

## PPSSPP

`src/hw/psp/ge_exact.cpp` has tables of numbers (the reciprocals, roots, powers and slopes of the PSP's graphics engine), and
`tests/tests_ge_exact.cpp` and `tests/tests_ge_exact_draw.cpp` have values that a PSP gave, from
[PPSSPP](https://github.com/hrydgard/ppsspp) (`GPU/Software/GEMath.cpp`, `unittest/TestGEMath.cpp`). So are the tables of the
PSP's vector unit in `src/cpu/allegrex/vfpu_tables.inc` (`Core/MIPS/MIPSVFPUUtils.cpp`), and values in `tests/tests_vfpu_exact.cpp`
from the project's issues 16946 and 21070.

Copyright (c) 2012- PPSSPP Project. Licensed under the GNU General Public License, version 2.0 or any later version; here
under version 2, which is this repository's [LICENSE](LICENSE).

## Fetched at build time, not stored in this repository

- Mbed TLS (https://github.com/Mbed-TLS/mbedtls), Apache-2.0 or GPL-2.0-or-later.
- miniz (https://github.com/richgel999/miniz), MIT.
- SIMDe (https://github.com/simd-everywhere/simde), MIT. Only for a build for 64-bit ARM.
- Unicorn (https://github.com/unicorn-engine/unicorn), GPL-2.0 (it is QEMU 5.0.1's
  translator; some of its files are LGPL-2.1 or BSD/MIT, as its own notices say).
  Commit `7c5db94191defc1e04a4f66f4eb1220903cba837`. It is **patched** before it is built:
  the patches are the `*.patch` files in [third_party/unicorn](third_party/unicorn),
  described in its README, and `apply.cmake` there applies them. The ARM cores
  (`src/cpu/arm`) are the only code that uses it. Linking it is why VitaEMU as a whole
  is GPL-2.0-only ([LICENSE](LICENSE)).
