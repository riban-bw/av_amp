#pragma once
// Imported from JavaScript (Math.*).
float powf(float x, float y);
float cosf(float x);
float sinf(float x);
float log10f(float x);
#define isnan(x) __builtin_isnan(x)
#define fabsf(x) __builtin_fabsf(x)
