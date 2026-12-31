/* The player library's reading of samples that are not in memory
   (2.0.0-rc.19: micromod_set_sample_source, micromod_trace_audio) with the
   32-bit "long" the library has on the fox: the library is built with
   -Dlong=int (run.sh), as for the page's preview (mod_ref.c), and this file
   takes the same after the system's headers.
   A MOD is played once from one block of memory and once with every sample
   handed over in pieces of at most 512 bytes at the offsets the fox's
   sector cache uses; the two must be the same, sample for sample; and the
   trace must ask for the same pieces in the same order as the playing.
     mod_trace32_check file.mod ...                                        */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
/* from here on "long" is 32 bits, as in the library built beside this file */
#define long int
#include "micromod.h"

static signed char *file;
static long sampleOff[32], sampleLen[32], asked, askedSum;

static const signed char *source(long inst, unsigned long index, unsigned long *first, unsigned long *end, long trace) {
	unsigned long off, start, lo, hi;
	static signed char page[512];
	if (inst < 1 || inst > 31 || index >= (unsigned long) sampleLen[inst]) return 0;
	off = (unsigned long) sampleOff[inst] + index;
	start = off / 512 * 512;
	lo = start > (unsigned long) sampleOff[inst] ? start - (unsigned long) sampleOff[inst] : 0;
	hi = start + 512 - (unsigned long) sampleOff[inst];
	if (hi > (unsigned long) sampleLen[inst]) hi = (unsigned long) sampleLen[inst];
	*first = lo;
	*end = hi;
	asked++;
	askedSum = askedSum * 31 + (long) (start / 512) + inst;
	if (trace) return page;
	/* one page, written over at every asking: what was handed out before is gone */
	memcpy(page, file + sampleOff[inst] + lo, hi - lo);
	return page - lo;
}

int main(int argc, char **argv) {
	int a, bad = 0;
	for (a = 1; a < argc; a++) {
		FILE *f = fopen(argv[a], "rb");
		long size, len, i, npat = 0, nchan = 4, at, total, n, patBytes, same = 1, playAsked, playSum;
		signed char *copy, *samples[32];
		unsigned char *patterns[128];
		short st[256], st2[256];
		if (!f) { printf("cannot open %s\n", argv[a]); return 2; }
		fseek(f, 0, SEEK_END); size = (int) ftell(f); fseek(f, 0, SEEK_SET);
		file = malloc(size); copy = malloc(size);
		if (fread(file, 1, size, f) != (size_t) size) return 2;
		fclose(f);
		memcpy(copy, file, size);
		len = micromod_calculate_mod_file_len(file);
		if (len <= 0 || len > size) { printf("%s: not a MOD\n", argv[a]); return 2; }
		for (i = 0; i < 128; i++) if ((file[952 + i] & 0x7F) >= npat) npat = (file[952 + i] & 0x7F) + 1;
		at = 0;
		for (i = 1; i < 32; i++) { sampleLen[i] = (((file[i * 30 + 12] & 0xFF) << 8) | (file[i * 30 + 13] & 0xFF)) * 2; at += sampleLen[i]; }
		patBytes = (len - 1084 - at) / npat;
		nchan = patBytes / 256;
		at = 1084 + npat * patBytes;
		for (i = 1; i < 32; i++) { sampleOff[i] = at; at += sampleLen[i]; samples[i] = 0; }
		samples[0] = 0;
		for (i = 0; i < 128; i++) patterns[i] = (unsigned char *) file + 1084 + (i < npat ? i : 0) * patBytes;
		/* the trace first: which pieces */
		if (micromod_initialise_parts(file, patterns, samples, 22050) < 0) return 2;
		micromod_set_sample_source(source);
		micromod_set_gain(32);
		total = micromod_calculate_song_duration(900 * 22050, 0);
		asked = askedSum = 0;
		for (at = 0; at < total; at += n) { n = total - at > 128 ? 128 : total - at; micromod_trace_audio(n); }
		playAsked = asked; playSum = askedSum;
		if (micromod_sample_fault()) same = 0;
		/* then played in pieces, against the same library playing from one block (it has one state: turn by turn is not possible, so the pieces' output is kept) */
		{
			short *all = malloc((size_t) total * 2 * sizeof(short));
			if (micromod_initialise_parts(file, patterns, samples, 22050) < 0) return 2;
			micromod_set_sample_source(source);
			micromod_set_gain(32);
			micromod_calculate_song_duration(900 * 22050, 0);
			asked = askedSum = 0;
			for (at = 0; at < total; at += n) {
				n = total - at > 128 ? 128 : total - at;
				memset(st, 0, sizeof(st));
				micromod_get_audio(st, n);
				memcpy(all + at * 2, st, (size_t) n * 2 * sizeof(short));
			}
			if (micromod_sample_fault() || asked != playAsked || askedSum != playSum) same = 0;
			if (micromod_initialise(copy, 22050) < 0) return 2;
			micromod_set_gain(32);
			micromod_calculate_song_duration(900 * 22050, 0);
			for (at = 0; at < total; at += n) {
				n = total - at > 128 ? 128 : total - at;
				memset(st2, 0, sizeof(st2));
				micromod_get_audio(st2, n);
				if (memcmp(all + at * 2, st2, (size_t) n * 2 * sizeof(short)) != 0) { same = 0; break; }
			}
			free(all);
		}
		printf("%s %s: %d channels, %d samples (stereo), %d pieces asked for; trace and playing ask alike\n", same ? "ok  " : "FAIL", argv[a], (int) nchan, (int) total, (int) asked);
		if (!same) bad++;
		free(file); free(copy);
	}
	printf("MOD samples read in pieces, 32-bit long: %d files, %d failed\n", argc - 1, bad);
	return bad ? 1 : 0;
}
