# Third-party notices

Paddock's own code is under the MIT License (see `LICENSE`). It uses and ships the following.

## Qt 6.12.1

Paddock uses the Qt modules Core, Gui, Widgets, Network, Concurrent and Svg from
[Qt](https://www.qt.io/), © The Qt Company Ltd. and other contributors, under the
**GNU Lesser General Public License v3** (`licenses/LGPL-3.0-only.txt`, which builds on
`licenses/GPL-3.0-only.txt`).

- Paddock links to Qt dynamically. The installer places the unmodified Qt DLLs (`Qt6*.dll` and the
  `platforms`, `styles`, `imageformats`, `iconengines`, `tls` and similar plugin folders) next to `Paddock.exe`.
  You may replace them with your own build of the same Qt version; Paddock loads whatever DLLs are in its folder.
- The Qt source code is available from <https://download.qt.io/official_releases/qt/6.12/6.12.1/> and
  <https://code.qt.io/>. Qt was not modified for Paddock.
- Some Qt plugins ship third-party code under their own permissive licenses; see the Qt documentation at
  <https://doc.qt.io/qt-6/licenses-used-in-qt.html>.

## Microsoft Visual C++ runtime

The installer includes the Visual C++ runtime DLLs (`msvcp140*.dll`, `vcruntime140*.dll`, `concrt140.dll`),
redistributed under the Visual Studio redistribution terms.

## Downloaded at run time, not shipped

Paddock downloads these on your request; they keep their own licenses:

- [llama.cpp](https://github.com/ggml-org/llama.cpp) builds (MIT) and NVIDIA's CUDA runtime DLLs that llama.cpp
  publishes with them (NVIDIA CUDA EULA).
- Models from Hugging Face, each under the license on its model page.
- Coding tools you choose to install (Claude Code, OpenCode, Codex, Qwen Code, Aider), under their own terms.
