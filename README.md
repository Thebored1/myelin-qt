# Myelin Notes

A small desktop notes app built with Qt Widgets.

## Features

- Create, edit and delete notes
- Search across titles and note content
- Auto-save (500 ms debounce) plus `Ctrl+S`
- Typora-style Markdown editing: the line under the cursor stays raw, everything else renders inline (headings, emphasis, lists, tables, code)
- One JSON file per note, saved atomically

## Requirements

- CMake 3.16+
- A C++20 compiler
- Qt 6.5+ (Core, Gui and Widgets)
- md4c (development package: `libmd4c-dev` on Debian/Ubuntu)

## Build and run

```sh
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build
./build/myelin-notes
```

## Where notes are stored

Notes live in `QStandardPaths::AppDataLocation/notes`, e.g.
`~/.local/share/Myelin/Myelin Notes/notes` on Linux.

## Licensing

Only Qt modules available under the **LGPLv3** are used:

- Qt Core
- Qt Gui
- Qt Widgets

No GPL-only Qt modules (such as Qt Charts, Qt Data Visualization or
Qt Virtual Keyboard) are used. Qt is linked dynamically, as required when
using it under the LGPL.

Markdown rendering uses **md4c** (MIT licensed), linked as an external
library. No anti-tamper or license-check code is present.