# Third-Party Notices & Attributions

This repository's original C++20 source code, build scripts, and documentation are licensed under the **MIT License** (see [`LICENSE`](LICENSE)).

The project also incorporates, vendors, or builds upon the following third-party open-source projects and community research. Their respective copyright notices, licenses, and attribution terms are preserved below.

---

## 1. Dear ImGui (v1.91.8)

- **Location in repository**: `third_party/imgui/` (full license text also in [`third_party/imgui/LICENSE.txt`](third_party/imgui/LICENSE.txt))
- **Upstream**: <https://github.com/ocornut/imgui>
- **License**: MIT License

```text
The MIT License (MIT)

Copyright (c) 2014-2025 Omar Cornut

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

---

## 2. DRIVER HUD

- **Author**: FireScallion
- **Scope**: Selected field semantics, entity/equipment identity mappings, and HUD layout contracts adapted into native C++20.
- **License**: MIT License

```text
MIT License

Copyright (c) 2026 FireScallion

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

---

## 3. HD2Runtime

- **Author**: SkyeShade
- **Upstream**: <https://github.com/SkyeShade/HD2Runtime>
- **Scope**: Uses research, memory layout references, and entity/catalog findings from HD2Runtime by SkyeShade.

```text
Copyright (c) 2026 SkyeShade (https://github.com/SkyeShade/HD2Runtime)

Uses code / research from HD2Runtime by SkyeShade. Provided "as is", without
warranty of any kind. Unofficial fan project not affiliated with, endorsed by,
or sponsored by Arrowhead Game Studios or Sony Interactive Entertainment.
```

---

## 4. Game Assets & Trademarks Disclaimer

Helldivers 2 and all associated trademarks, icons, and in-game assets are the property of their respective owners (Arrowhead Game Studios / Sony Interactive Entertainment). This repository does not distribute extracted game texture blobs (`.deflate`), standalone `.wav` tracks, or game binaries. Optional atlas generation (`tools_generate_minimal_assets.py`) operates solely on user-supplied assets extracted locally by the user.
