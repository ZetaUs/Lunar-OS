#ifndef AUDIO_HDA_H
#define AUDIO_HDA_H

int audio_hda_init(void);
void audio_hda_set_volume(unsigned int percent);
int audio_hda_beep_start(unsigned int frequency_code);
void audio_hda_beep_stop(void);

#endif
