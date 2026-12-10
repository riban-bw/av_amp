// Hardware presence. The number of PCM1808 boards is a build setting
// (AMP_ADCS); nothing is detected at run time. The PCM5102As cannot be
// detected and are assumed fitted.
#pragma once

// Recompute mixer_in_present: the ADCs are always present, USB while playback
// is enabled (S/PDIF is set by spdif.c).
void hw_refresh_presence(void);
