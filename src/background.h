#pragma once

#include "common.h"

HBITMAP LoadEmbeddedBackground(int width, int height, COLORREF top = RGB(255, 255, 255),
                               COLORREF bottom = RGB(255, 255, 255));
