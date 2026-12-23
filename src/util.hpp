#pragma once

#ifndef UTIL_H_
#define UTIL_H_

#include <cmath>
#include "daisy_patch.h"

#ifndef M_PI
#define M_PI 3.14159265358979323846f
#endif

void writeString(daisy::DaisyPatch* patch, int x, int y, const char* s);
float v_freq(float v);

#endif