/* Host tests only (C and C++): a small MOD whose song never ends, and two
   ordinary ones beside it (2.0.0-rc.20).

   Four channels, one pattern, no samples: 2,108 bytes. A pattern loop is two
   effects on one channel: E60 marks a row, E6n goes back to it n times.
   Two channels that do that at different rows start each other again: the
   song goes round in its one pattern for ever. Nothing in the header tells,
   and every check of the header lets the file through.

     loops 0  no loop; 64 rows of 6 ticks for every place in the order table
     loops 1  one channel loops, twice; the song ends
     loops 2  two channels loop; it never ends

   'orders' (1..127): how many times the pattern stands in the order table.
   At the fox's 22050 samples a second one place without a loop is 169,344
   samples (7.68 s): 117 of them are 898.6 s, 118 are 906.2 s. */
#ifndef LOOPMOD_H
#define LOOPMOD_H
#include <string.h>

#define LOOPMOD_BYTES ( 1084 + 1024 )
#define LOOPMOD_ORDER_SAMPLES 169344
/* The most the fox and the page play of one file: 15 minutes (src/mod.h,
   web/preview.js). In samples at 22050 a second. */
#define LOOPMOD_LIMIT ( 900 * 22050 )
#define LOOPMOD_ORDERS_OK 117   /* the last that is within it */
#define LOOPMOD_ORDERS_LONG 118 /* the first that is not */

static inline void loopmod_effect( unsigned char *d, int row, int channel, int param ) {
	d[ 1084 + row * 16 + channel * 4 + 2 ] = 0x0E;
	d[ 1084 + row * 16 + channel * 4 + 3 ] = (unsigned char) ( 0x60 | param );
}

static inline void loopmod_make( unsigned char d[ LOOPMOD_BYTES ], int orders, int loops ) {
	memset( d, 0, LOOPMOD_BYTES );
	memcpy( d, "loop", 4 );
	memcpy( d + 1080, "M.K.", 4 );
	d[ 950 ] = (unsigned char) orders;
	if( loops >= 1 ) {
		loopmod_effect( d, 0, 0, 0 );
		loopmod_effect( d, 5, 0, 1 );
		loopmod_effect( d, 12, 0, 1 );
	}
	if( loops >= 2 ) {
		loopmod_effect( d, 0, 1, 0 );
		loopmod_effect( d, 10, 1, 1 );
	}
}

#ifdef __cplusplus
#include <string>
static inline std::string loopMod( int orders, int loops ) {
	std::string d( LOOPMOD_BYTES, '\0' );
	loopmod_make( (unsigned char *) &d[ 0 ], orders, loops );
	return d;
}
#endif
#endif
