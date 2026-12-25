#ifndef MEDIA_TOOLS_H
#define MEDIA_TOOLS_H

// MCP tools for MediaPlayer: play a stream URL, play a built-in radio
// station (VOV, music) or podcast (VOV, VnExpress), stop. Call once, after
// MediaPlayer::Initialize.
void RegisterMediaTools();

// From a station or podcast episode to the next one, or with step -1 to the
// one before it: the next episode is the older one. False if what is on is not
// one of a list. The main task.
bool SkipMedia(int step);

#endif  // MEDIA_TOOLS_H
