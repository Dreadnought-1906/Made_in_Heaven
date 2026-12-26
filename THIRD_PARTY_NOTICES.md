# Third-Party Notices

`Made_in_Heaven` incorporates the following open-source libraries located under `third_party/`.

---

## 1. MinHook (including HDE32 / HDE64)
- **License**: BSD 2-Clause License
- **Source**: `third_party/minhook/LICENSE.txt`
- **Copyright**:
  - MinHook: Copyright (C) 2009-2017 Tsuda Kageyu. All rights reserved.
  - Hacker Disassembler Engine 32 C / 64 C: Copyright (c) 2008-2009, Vyacheslav Patkov. All rights reserved.

```text
Redistribution and use in source and binary forms, with or without
modification, are permitted provided that the following conditions
are met:

 1. Redistributions of source code must retain the above copyright
    notice, this list of conditions and the following disclaimer.
 2. Redistributions in binary form must reproduce the above copyright
    notice, this list of conditions and the following disclaimer in the
    documentation and/or other materials provided with the distribution.

THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS
"AS IS" AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED
TO, THE IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A
PARTICULAR PURPOSE ARE DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT HOLDER
OR CONTRIBUTORS BE LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL,
EXEMPLARY, OR CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT LIMITED TO,
PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES; LOSS OF USE, DATA, OR
PROFITS; OR BUSINESS INTERRUPTION) HOWEVER CAUSED AND ON ANY THEORY OF
LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT (INCLUDING
NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE OF THIS
SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.
```

---

## 2. SoundTouch Audio Processing Library
- **License**: GNU Lesser General Public License, Version 2.1 (`LGPL-2.1`)
- **Source**: `third_party/soundtouch/COPYING.TXT`
- **Copyright**: Copyright (c) Olli Parviainen
- **Project**: SoundTouch (`http://www.surina.net/soundtouch`)

### Important Distribution Notice (Static Linking under LGPL-2.1)
In the current `Made_in_Heaven` build configuration (`CMakeLists.txt`), **SoundTouch is statically linked into `Made_in_Heaven-hook.dll`**.

Under **LGPL-2.1 Section 6**, if you redistribute binaries that statically link SoundTouch, you must:
1. Include a copy of the LGPL-2.1 license text (`COPYING.TXT`) and give prominent notice that SoundTouch is used and covered by LGPL-2.1.
2. Provide the recipient with the ability to modify SoundTouch and relink the work—for example, by distributing the **complete corresponding source code** (published on GitHub: https://github.com/Dreadnought-1906/Made_in_Heaven ) or relinkable object files, OR by changing the build to **dynamically link** SoundTouch as a separate DLL (`SoundTouch.dll`).

The full LGPL-2.1 license text is located at:
- Source repository: `third_party/soundtouch/COPYING.TXT`
- Release archive root: `COPYING.TXT`

---

## 3. Dear ImGui
- **License**: The MIT License (MIT)
- **Source**: `third_party/imgui/LICENSE.txt`
- **Copyright**: Copyright (c) 2014-2026 Omar Cornut

```text
The MIT License (MIT)

Copyright (c) 2014-2026 Omar Cornut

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
