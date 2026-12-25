#pragma once

// Myelin build of MicroTeX: hand-written equivalent of lib/microtexconfig.h.in
// (the only file upstream generates at configure time). HAVE_AUTO_FONT_FIND is
// deliberately off: the math font is compiled into the binary as a Qt resource,
// nothing is looked up on disk or in the environment.

#define MICROTEX_VERSION_MAJOR 1
#define MICROTEX_VERSION_MINOR 0
#define MICROTEX_VERSION_PATCH 0
