#include "util.hpp"

/**
 * @brief Shortcut function to write C strings at a given cursor position.
 *
 * @param patch Hardware
 * @param x position
 * @param y position
 * @param s null-terminated string
 */
void writeString(daisy::DaisyPatch* patch, int x, int y, const char* s)
{
    patch->display.SetCursor(x, y);
    patch->display.WriteString(s, Font_6x8, true);
}

/**
 * @brief Convert voltage to frequency (1V/Oct with C3 = 0V).
 *
 * @param v Voltage (0-5V)
 * @return Frequency in Hz
 */
float v_freq(float v)
{
    const float midi_note = v * 12.0f + 48.0f;
    return 440.0f * powf(2.0f, (midi_note - 69.0f) / 12.0f);
}