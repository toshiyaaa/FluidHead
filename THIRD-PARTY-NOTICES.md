# Third-party software in FluidHead

FluidHead is licensed under the GNU General Public License version 3 (see LICENSE).
The Windows installer also contains the following software.

### Qt 6.8.3
- Files: `Qt6Core.dll`, `Qt6Gui.dll`, `Qt6Network.dll`, `Qt6Svg.dll`, `Qt6Widgets.dll` and plugins (`platforms/`, `styles/`, `imageformats/`, `iconengines/`). The Japanese Qt translation `qtbase_ja` is built into `FluidHead.exe`
- Copyright (C) The Qt Company Ltd. and other contributors
- License: used under the LGPLv3 (`licenses/qt/LGPL-3.0-only.txt`, which refers to `licenses/qt/GPL-3.0-only.txt`). Qt EntryPoint is BSD-3-Clause (`licenses/qt/BSD-3-Clause.txt`)
- Code included in Qt (FreeType, HarfBuzz, libpng, PCRE2, XSVG and others), with copyrights and license texts: `licenses/qt/ATTRIBUTIONS.md`
- Source: https://download.qt.io/archive/qt/6.8/6.8.3/single/
- Qt is used as shared libraries. The DLLs in the installation folder can be replaced with compatible modified versions.

### python-elgato-streamdeck
- The USB protocol of the Stream Deck models (`src/deck/DeckProtocol.*`) was written in C++ after this library; its code is not included
- Copyright Dean Camera and contributors. License (permissive): `licenses/python-elgato-streamdeck/LICENSE`
- Source: https://github.com/abcminiuser/python-elgato-streamdeck
- Stream Deck is a trademark of its owner. FluidHead is not a product of Elgato and is not endorsed by it.

### Microsoft Visual C++ runtime
- Files: `msvcp140*.dll`, `vcruntime140*.dll`
- Redistributable files under the Microsoft Visual Studio license terms, placed next to the application.

### Inno Setup
- The installer and uninstaller are made with Inno Setup (Copyright (C) 1997-2025 Jordan Russell, Martijn Laan), under the Inno Setup License.

### Source code
The source of FluidHead is published at https://github.com/toshiyaaa/FluidHead. The source of each released version is its tag (for example `v0.8.0-beta`), also recorded in `licenses/BUILD-INFO.txt`.

For the GPL and LGPL software included in a distributed version, the corresponding source is provided on request. This offer is valid for at least three years from the last distribution of that version. Contact the distributor, Fukuoka Shimin Hall Service, Inc., at `apps@fhs.fukuoka.jp` with the product name, the version and the software needed. Electronic delivery is free of charge.
