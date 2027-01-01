/* The sectors the drive reads next, where it's known well before: the one a seek goes to, and those a
 * paused drive drifts back over. A thread of its own reads them, so that the emulation doesn't wait
 * for an image that takes long to reach a place (a compressed one). It only changes when the host
 * reads: the drive's timing and what it reads are the same without it. */
#ifndef DISC_AHEAD_H
#define DISC_AHEAD_H

#include <stdbool.h>
#include <stdint.h>

struct Disc;

// For the disc the drive reads from now on; NULL for none, or for one that's in memory already. No
// read of the last disc is left when it returns, so call it before that disc is closed.
void discAheadSet(struct Disc* disc);
// A seek there begins. What was asked for before and hasn't begun is dropped, here and below.
void discAheadSeek(int32_t lba);
// The drive reads lba next, then a sector every step back from it, to end
void discAheadBack(int32_t lba, int32_t step, int32_t end);
// disc.h's reads, with the thread kept out of the library meanwhile
void discAheadRaw(struct Disc* disc, int32_t lba, uint8_t* buf);
void discAheadPw(struct Disc* disc, int32_t lba, uint8_t* pw);

#endif
