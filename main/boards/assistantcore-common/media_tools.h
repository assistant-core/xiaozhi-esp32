#ifndef MEDIA_TOOLS_H
#define MEDIA_TOOLS_H

// The self.media.* tools for MediaPlayer: a song by name (Zing MP3), a built-in
// radio station or podcast, or a link, and their control. Call once.
void RegisterMediaTools();

// From a station or podcast episode to the next one, or with step -1 to the
// one before it: the next episode is the older one. False if what is on is not
// one of a list. The main task.
bool SkipMedia(int step);

#endif  // MEDIA_TOOLS_H
