/* What the setting "modVolume" means (2.0.0-rc.20). The player library makes
   a channel's level of its volume (0..64) and that setting (1..256), and
   adds sample * level. It kept the level in 8 bits: from 128 up a loud note
   came out at a low level, or at none.
   Here every MOD given on the command line is played at 32 and then louder:
   twice the setting is twice the output, sample for sample, and 256 is eight
   times 32. All of it in the 16 bits of the library's own buffer: what is
   too loud for those goes round there, as it always did, and is counted
   here ("too loud").
     mod_level_check file.mod ...
   Built twice by run.sh: with the host's "long", and (LONG32) with the 32-bit
   one the library has on the fox. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef LONG32
#define long int
#endif
#include "micromod.h"

#define LIMIT ( 900 * 22050 ) /* src/mod.h */

static long asked;
static long stopSoon( void ) { return ++asked >= 7; }

static void block( short *st, long n ) {
	memset( st, 0, (size_t) n * 2 * sizeof( short ) );
	micromod_get_audio( st, n );
}

int main( int argc, char **argv ) {
	static const long gains[] = { 64, 128, 192, 256 };
	long failed = 0, a, g;
	for( a = 1; a < argc; a++ ) {
		FILE *f = fopen( argv[ a ], "rb" );
		long size, total, at, n, i, k, peak = 0, bad = 0;
		signed char *file;
		short *all, st[ 256 ];
		if( !f ) { printf( "cannot open %s\n", argv[ a ] ); return 2; }
		fseek( f, 0, SEEK_END ); size = (int) ftell( f ); fseek( f, 0, SEEK_SET );
		file = malloc( size );
		if( fread( file, 1, size, f ) != (size_t) size ) return 2;
		fclose( f );
		if( micromod_calculate_mod_file_len( file ) > size || micromod_initialise( file, 22050 ) < 0 ) { printf( "%s: not a MOD\n", argv[ a ] ); return 2; }
		if( micromod_mute_channel( -1 ) != 4 ) { printf( "%s: not a MOD of four channels\n", argv[ a ] ); return 2; }
		micromod_set_gain( 32 ); /* before the count, as src/mod.cpp: the count goes back to the song's start, and makes the first levels */
		total = micromod_calculate_song_duration( LIMIT, 0 );
		if( total <= 0 ) return 2;
		all = malloc( (size_t) total * 2 * sizeof( short ) );
		for( at = 0; at < total; at += n ) {
			n = total - at > 128 ? 128 : total - at;
			block( all + at * 2, n );
		}
		for( i = 0; i < total * 2; i++ ) if( abs( all[ i ] ) > peak ) peak = abs( all[ i ] );
		printf( "%s: %d values; too loud", argv[ a ], (int) total * 2 );
		for( g = 0; g < 4; g++ ) {
			long times = gains[ g ] / 32, wrong = 0, louder = 0;
			if( micromod_initialise( file, 22050 ) < 0 ) return 2;
			micromod_set_gain( gains[ g ] );
			/* (a count that is stopped half way leaves the song at its start) */
			asked = 0;
			if( micromod_calculate_song_duration( LIMIT, stopSoon ) != -2 ) return 2;
			for( at = 0; at < total; at += n ) {
				n = total - at > 128 ? 128 : total - at;
				block( st, n );
				for( k = 0; k < n * 2; k++ ) {
					int want = all[ at * 2 + k ] * (int) times;
					wrong += st[ k ] != (short) want;
					louder += want > 32767 || want < -32768;
				}
			}
			printf( "%s %d at %d", g ? "," : "", (int) louder, (int) gains[ g ] );
			if( wrong ) printf( " (FAIL: %d are not %d times those at 32)", (int) wrong, (int) times );
			bad += wrong;
		}
		if( peak < 1000 ) { printf( " (FAIL: hardly a sound in it, peak %d)", (int) peak ); bad++; }
		printf( "\n" );
		if( bad ) failed++;
		free( all );
		free( file );
	}
	printf( "MOD volume 64, 128, 192, 256 against 32, %d-bit long: %d files, %d failed\n", (int) sizeof( long ) * 8, (int) argc - 1, (int) failed );
	return failed ? 1 : 0;
}
