#include "disc-ahead.h"
#include <pthread.h>
#include <string.h>
#include "disc.h"

// A paused drive takes AHEAD steps in some 40 ms, and a compressed image up to 25 to reach a place
// (on a slow handheld). More are kept than that, as run-ahead reads the last ones again.
enum { SECTOR = 2352 + 96, AHEAD = 6, KEPT = 16 };

static struct {
	struct Disc* disc;
	pthread_t thread;
	pthread_mutex_t lock;
	pthread_cond_t changed;
	bool running, quit, busy;
	bool ownSubq;           // the image has its own subchannel, which discReadPw may read from the file
	int32_t want[AHEAD];    // the sectors to read, the next one first
	int wants;
	struct {
		bool ready;
		int32_t lba;
		uint8_t data[SECTOR];
	} kept[KEPT];
	int next;               // the one to fill next (being filled while busy)
} ahead = { .lock = PTHREAD_MUTEX_INITIALIZER, .changed = PTHREAD_COND_INITIALIZER };

static void* readAhead(void* unused) {
	(void) unused;
	pthread_mutex_lock(&ahead.lock);
	while (!ahead.quit) {
		if (!ahead.wants) {
			pthread_cond_wait(&ahead.changed, &ahead.lock);
			continue;
		}
		int const k = ahead.next;
		int32_t const lba = ahead.want[0];
		memmove(ahead.want, ahead.want + 1, (size_t) --ahead.wants * sizeof *ahead.want);
		ahead.kept[k].ready = false;
		ahead.kept[k].lba = lba;
		ahead.busy = true;
		pthread_mutex_unlock(&ahead.lock);
		discReadRaw(ahead.disc, lba, ahead.kept[k].data);
		pthread_mutex_lock(&ahead.lock);
		ahead.busy = false;
		ahead.kept[k].ready = true;
		ahead.next = (k + 1) % KEPT;
		pthread_cond_broadcast(&ahead.changed);
	}
	pthread_mutex_unlock(&ahead.lock);
	return NULL;
}

void discAheadSet(struct Disc* disc) {
	if (ahead.running) {
		pthread_mutex_lock(&ahead.lock);
		ahead.quit = true;
		pthread_cond_broadcast(&ahead.changed);
		pthread_mutex_unlock(&ahead.lock);
		pthread_join(ahead.thread, NULL);
	}
	ahead.running = ahead.quit = false;
	ahead.wants = 0;
	for (int i = 0; i < KEPT; i++) ahead.kept[i].ready = false;
	ahead.disc = disc;
	ahead.ownSubq = disc && discHasSubq(disc);
}

// Where a sector is kept (ready, or being read), or -1
static int find(int32_t lba) {
	for (int i = 0; i < KEPT; i++)
		if ((ahead.kept[i].ready || (ahead.busy && i == ahead.next)) && ahead.kept[i].lba == lba) return i;
	return -1;
}

void discAheadBack(int32_t lba, int32_t step, int32_t end) {
	if (!ahead.disc) return;
	pthread_mutex_lock(&ahead.lock);
	ahead.wants = 0;
	for (int i = 0; i < AHEAD && lba >= end; i++, lba -= step)
		if (find(lba) < 0) ahead.want[ahead.wants++] = lba;
	if (ahead.wants && !ahead.running) ahead.running = !pthread_create(&ahead.thread, NULL, readAhead, NULL);
	if (!ahead.running) ahead.wants = 0;
	if (ahead.wants) pthread_cond_broadcast(&ahead.changed);
	pthread_mutex_unlock(&ahead.lock);
}

void discAheadSeek(int32_t lba) {
	discAheadBack(lba, 1, lba);
}

// With the lock held: drops the reads that haven't begun and waits for one that has. The library is
// the caller's until it asks for more.
static void takeOver(void) {
	ahead.wants = 0;
	while (ahead.busy) pthread_cond_wait(&ahead.changed, &ahead.lock);
}

void discAheadRaw(struct Disc* disc, int32_t lba, uint8_t* buf) {
	if (disc == ahead.disc && ahead.running) {
		pthread_mutex_lock(&ahead.lock);
		int const k = find(lba);
		if (k >= 0) {
			while (!ahead.kept[k].ready) pthread_cond_wait(&ahead.changed, &ahead.lock);
			memcpy(buf, ahead.kept[k].data, SECTOR);
		} else
			takeOver();
		pthread_mutex_unlock(&ahead.lock);
		if (k >= 0) return;
	}
	discReadRaw(disc, lba, buf);
}

void discAheadPw(struct Disc* disc, int32_t lba, uint8_t* pw) {
	if (disc == ahead.disc && ahead.running && ahead.ownSubq) {
		pthread_mutex_lock(&ahead.lock);
		takeOver();
		pthread_mutex_unlock(&ahead.lock);
	}
	discReadPw(disc, lba, pw);
}
