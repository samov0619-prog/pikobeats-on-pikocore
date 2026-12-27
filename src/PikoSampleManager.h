#pragma once
#include <stdint.h>

void piko_sample_manager_set_ready();
void piko_sample_manager_core();
#if PIKO_CLEAN_AUDIO && PIKO_USB_MIDI_OUT
void piko_sample_manager_init_midi();
void piko_sample_manager_midi_note(uint8_t note, uint8_t velocity, uint32_t epoch, uint32_t due_us);
#endif
