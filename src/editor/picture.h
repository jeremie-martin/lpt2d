#pragma once

// What the numbers of measure.h say about a picture at a glance.

#include "measure.h"

// Share of the pixels that are white, or cannot be told from it: L* 99 and over.
double burnt(const Tone& tone);

// Where the colour of a picture is: the 60 degrees of Oklab hue that hold most of it.
struct MainHue {
    const char* name = ""; // of the middle of what they hold
    double share = 0.0;    // of all the chroma
};
// Nothing for a picture with hardly any colour, whose hues mean nothing.
MainHue main_hue(const Colors& colors);
