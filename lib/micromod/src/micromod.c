
#include "micromod.h"

#define MAX_CHANNELS 16
#define FP_SHIFT 14
#define FP_ONE   16384
#define FP_MASK  16383

static const char *MICROMOD_VERSION = "Micromod Protracker replay 20260303 (c)mumart@gmail.com";

struct note {
	unsigned short key;
	unsigned char instrument, effect, param;
};

struct instrument {
	unsigned char volume, fine_tune;
	unsigned long loop_start, loop_length;
	signed char *sample_data;
};

struct channel {
	struct note note;
	/* SmartFOX 2.0.0-rc.20: ampl, the channel's level, in 16 bits. With the
	   volume at its most (64) it is twice the gain, up to 512 for the fox's
	   setting: in 8 bits a gain of 128 or more came round to a low level. */
	unsigned short period, porta_period, ampl;
	unsigned long sample_offset, sample_idx, step;
	unsigned char volume, panning, fine_tune, mute;
	unsigned char id, instrument, assigned, porta_speed, pl_row, fx_count;
	unsigned char vibrato_type, vibrato_phase, vibrato_speed, vibrato_depth;
	unsigned char tremolo_type, tremolo_phase, tremolo_speed, tremolo_depth;
	signed char tremolo_add, vibrato_add, arpeggio_add;
};

static const unsigned short fine_tuning[] = {
	4340, 4308, 4277, 4247, 4216, 4186, 4156, 4126,
	4096, 4067, 4037, 4008, 3979, 3951, 3922, 3894
};

static const unsigned short arp_tuning[] = {
	4096, 3866, 3649, 3444, 3251, 3069, 2896, 2734,
	2580, 2435, 2299, 2170, 2048, 1933, 1825, 1722
};

static const unsigned char sine_table[] = {
	  0,  24,  49,  74,  97, 120, 141, 161, 180, 197, 212, 224, 235, 244, 250, 253,
	255, 253, 250, 244, 235, 224, 212, 197, 180, 161, 141, 120,  97,  74,  49,  24
};

static signed char *module_data;
static unsigned char *sequence;
/* SmartFOX 2.0.0-rc.18: one pointer per pattern, so that a module need not
   be one block of memory (micromod_initialise_parts). */
static unsigned char *pattern_ptr[ 128 ];
static long song_length, restart, num_patterns, num_channels;
static struct instrument instruments[ 32 ];

static long sample_rate, gain, c2_rate, tick_len, tick_offset;
static long pattern, break_pattern, row, next_row, tick;
static long speed, pl_count, pl_channel, random_seed;

static struct channel channels[ MAX_CHANNELS ];

/* SmartFOX 2.0.0-rc.19: an instrument whose sample is not in memory
   (samples[ n ] == 0 in micromod_initialise_parts) is read through this
   function, a piece at a time (micromod_set_sample_source). */
static micromod_sample_source *sample_source;
static long sample_fault, sample_trace;

static long calculate_num_patterns( signed char *module_header ) {
	long num_patterns, order_entry, pattern;
	num_patterns = 0;
	for( pattern = 0; pattern < 128; pattern++ ) {
		order_entry = module_header[ 952 + pattern ] & 0x7F;
		if( order_entry >= num_patterns ) num_patterns = order_entry + 1;
	}
	return num_patterns;
}

static long calculate_num_channels( signed char *module_header ) {
	long numchan;
	switch( ( module_header[ 1082 ] << 8 ) | module_header[ 1083 ] ) {
		case 0x4b2e: /* M.K. */
		case 0x4b21: /* M!K! */
		case 0x542e: /* N.T. */
		case 0x5434: /* FLT4 */
			numchan = 4;
			break;
		case 0x484e: /* xCHN */
			numchan = module_header[ 1080 ] - 48;
			break;
		case 0x4348: /* xxCH */
			numchan = ( ( module_header[ 1080 ] - 48 ) * 10 ) + ( module_header[ 1081 ] - 48 );
			break;
		default: /* Not recognised. */
			numchan = 0;
			break;
	}
	if( numchan > MAX_CHANNELS ) numchan = 0;
	return numchan;
}

static long unsigned_short_big_endian( signed char *buf, long offset ) {
	return ( ( buf[ offset ] & 0xFF ) << 8 ) | ( buf[ offset + 1 ] & 0xFF );
}

static void set_tempo( long tempo ) {
	tick_len = ( ( sample_rate << 1 ) + ( sample_rate >> 1 ) ) / tempo;
}

static void update_frequency( struct channel *chan ) {
	long period, volume;
	unsigned long freq;
	period = chan->period + chan->vibrato_add;
	period = period * arp_tuning[ chan->arpeggio_add ] >> 11;
	period = ( period >> 1 ) + ( period & 1 );
	if( period < 14 ) period = 6848;
	freq = c2_rate * 428 / period;
	chan->step = ( freq << FP_SHIFT ) / sample_rate;
	volume = chan->volume + chan->tremolo_add;
	if( volume > 64 ) volume = 64;
	if( volume < 0 ) volume = 0;
	chan->ampl = ( volume * gain ) >> 5;
}

static void tone_portamento( struct channel *chan ) {
	long source, dest;
	source = chan->period;
	dest = chan->porta_period;
	if( source < dest ) {
		source += chan->porta_speed;
		if( source > dest ) source = dest;
	} else if( source > dest ) {
		source -= chan->porta_speed;
		if( source < dest ) source = dest;
	}
	chan->period = source;
}

static void volume_slide( struct channel *chan, long param ) {
	long volume;
	volume = chan->volume + ( param >> 4 ) - ( param & 0xF );
	if( volume < 0 ) volume = 0;
	if( volume > 64 ) volume = 64;
	chan->volume = volume;
}

static long waveform( long phase, long type ) {
	long amplitude = 0;
	switch( type & 0x3 ) {
		case 0: /* Sine. */
			amplitude = sine_table[ phase & 0x1F ];
			if( ( phase & 0x20 ) > 0 ) amplitude = -amplitude;
			break;
		case 1: /* Saw Down. */
			amplitude = 255 - ( ( ( phase + 0x20 ) & 0x3F ) << 3 );
			break;
		case 2: /* Square. */
			amplitude = 255 - ( ( phase & 0x20 ) << 4 );
			break;
		case 3: /* Random. */
			amplitude = ( random_seed >> 20 ) - 255;
			random_seed = ( random_seed * 65 + 17 ) & 0x1FFFFFFF;
			break;
	}
	return amplitude;
}

static void vibrato( struct channel *chan ) {
	chan->vibrato_add = waveform( chan->vibrato_phase, chan->vibrato_type ) * chan->vibrato_depth >> 7;
}

static void tremolo( struct channel *chan ) {
	chan->tremolo_add = waveform( chan->tremolo_phase, chan->tremolo_type ) * chan->tremolo_depth >> 6;
}

static void trigger( struct channel *channel ) {
	long period, ins;
	ins = channel->note.instrument;
	if( ins > 0 && ins < 32 ) {
		channel->assigned = ins;
		channel->sample_offset = 0;
		channel->fine_tune = instruments[ ins ].fine_tune;
		channel->volume = instruments[ ins ].volume;
		if( instruments[ ins ].loop_length > 0 && channel->instrument > 0 )
			channel->instrument = ins;
	}
	if( channel->note.effect == 0x09 ) {
		channel->sample_offset = ( channel->note.param & 0xFF ) << 8;
	} else if( channel->note.effect == 0x15 ) {
		channel->fine_tune = channel->note.param;
	}
	if( channel->note.key > 0 ) {
		period = ( channel->note.key * fine_tuning[ channel->fine_tune & 0xF ] ) >> 11;
		channel->porta_period = ( period >> 1 ) + ( period & 1 );
		if( channel->note.effect != 0x3 && channel->note.effect != 0x5 ) {
			channel->instrument = channel->assigned;
			channel->period = channel->porta_period;
			channel->sample_idx = ( channel->sample_offset << FP_SHIFT );
			if( channel->vibrato_type < 4 ) channel->vibrato_phase = 0;
			if( channel->tremolo_type < 4 ) channel->tremolo_phase = 0;
		}
	}
}

static void channel_row( struct channel *chan ) {
	long effect, param, volume, period;
	effect = chan->note.effect;
	param = chan->note.param;
	chan->vibrato_add = chan->tremolo_add = chan->arpeggio_add = chan->fx_count = 0;
	if( !( effect == 0x1D && param > 0 ) ) {
		/* Not note delay. */
		trigger( chan );
	}
	switch( effect ) {
		case 0x3: /* Tone Portamento.*/
			if( param > 0 ) chan->porta_speed = param;
			break;
		case 0x4: /* Vibrato.*/
			if( ( param & 0xF0 ) > 0 ) chan->vibrato_speed = param >> 4;
			if( ( param & 0x0F ) > 0 ) chan->vibrato_depth = param & 0xF;
			vibrato( chan );
			break;
		case 0x6: /* Vibrato + Volume Slide.*/
			vibrato( chan );
			break;
		case 0x7: /* Tremolo.*/
			if( ( param & 0xF0 ) > 0 ) chan->tremolo_speed = param >> 4;
			if( ( param & 0x0F ) > 0 ) chan->tremolo_depth = param & 0xF;
			tremolo( chan );
			break;
		case 0x8: /* Set Panning (0-127). Not for 4-channel Protracker. */
			if( num_channels != 4 ) {
				chan->panning = ( param < 128 ) ? param : 127;
			}
			break;
		case 0xB: /* Pattern Jump.*/
			if( pl_count < 0 ) {
				break_pattern = param;
				next_row = 0;
			}
			break;
		case 0xC: /* Set Volume.*/
			chan->volume = param > 64 ? 64 : param;
			break;
		case 0xD: /* Pattern Break.*/
			if( pl_count < 0 ) {
				if( break_pattern < 0 ) break_pattern = pattern + 1;
				next_row = ( param >> 4 ) * 10 + ( param & 0xF );
				if( next_row >= 64 ) next_row = 0;
			}
			break;
		case 0xF: /* Set Speed.*/
			if( param > 0 ) {
				if( param < 32 ) tick = speed = param;
				else set_tempo( param );
			}
			break;
		case 0x11: /* Fine Portamento Up.*/
			period = chan->period - param;
			chan->period = period < 0 ? 0 : period;
			break;
		case 0x12: /* Fine Portamento Down.*/
			period = chan->period + param;
			chan->period = period > 65535 ? 65535 : period;
			break;
		case 0x14: /* Set Vibrato Waveform.*/
			if( param < 8 ) chan->vibrato_type = param;
			break;
		case 0x16: /* Pattern Loop.*/
			if( param == 0 ) /* Set loop marker on this channel. */
				chan->pl_row = row;
			if( chan->pl_row < row && break_pattern < 0 ) { /* Marker valid. */
				if( pl_count < 0 ) { /* Not already looping, begin. */
					pl_count = param;
					pl_channel = chan->id;
				}
				if( pl_channel == chan->id ) { /* Next Loop.*/
					if( pl_count == 0 ) { /* Loop finished. */
						/* Invalidate current marker. */
						chan->pl_row = row + 1;
					} else { /* Loop. */
						next_row = chan->pl_row;
					}
					pl_count--;
				}
			}
			break;
		case 0x17: /* Set Tremolo Waveform.*/
			if( param < 8 ) chan->tremolo_type = param;
			break;
		case 0x1A: /* Fine Volume Up.*/
			volume = chan->volume + param;
			chan->volume = volume > 64 ? 64 : volume;
			break;
		case 0x1B: /* Fine Volume Down.*/
			volume = chan->volume - param;
			chan->volume = volume < 0 ? 0 : volume;
			break;
		case 0x1C: /* Note Cut.*/
			if( param <= 0 ) chan->volume = 0;
			break;
		case 0x1E: /* Pattern Delay.*/
			tick = speed + speed * param;
			break;
	}
	update_frequency( chan );
}

static void channel_tick( struct channel *chan ) {
	long effect, param, period;
	effect = chan->note.effect;
	param = chan->note.param;
	chan->fx_count++;
	switch( effect ) {
		case 0x1: /* Portamento Up.*/
			period = chan->period - param;
			chan->period = period < 0 ? 0 : period;
			break;
		case 0x2: /* Portamento Down.*/
			period = chan->period + param;
			chan->period = period > 65535 ? 65535 : period;
			break;
		case 0x3: /* Tone Portamento.*/
			tone_portamento( chan );
			break;
		case 0x4: /* Vibrato.*/
			chan->vibrato_phase += chan->vibrato_speed;
			vibrato( chan );
			break;
		case 0x5: /* Tone Porta + Volume Slide.*/
			tone_portamento( chan );
			volume_slide( chan, param );
			break;
		case 0x6: /* Vibrato + Volume Slide.*/
			chan->vibrato_phase += chan->vibrato_speed;
			vibrato( chan );
			volume_slide( chan, param );
			break;
		case 0x7: /* Tremolo.*/
			chan->tremolo_phase += chan->tremolo_speed;
			tremolo( chan );
			break;
		case 0xA: /* Volume Slide.*/
			volume_slide( chan, param );
			break;
		case 0xE: /* Arpeggio.*/
			if( chan->fx_count > 2 ) chan->fx_count = 0;
			if( chan->fx_count == 0 ) chan->arpeggio_add = 0;
			if( chan->fx_count == 1 ) chan->arpeggio_add = param >> 4;
			if( chan->fx_count == 2 ) chan->arpeggio_add = param & 0xF;
			break;
		case 0x19: /* Retrig.*/
			if( chan->fx_count >= param ) {
				chan->fx_count = 0;
				chan->sample_idx = 0;
			}
			break;
		case 0x1C: /* Note Cut.*/
			if( param == chan->fx_count ) chan->volume = 0;
			break;
		case 0x1D: /* Note Delay.*/
			if( param == chan->fx_count ) trigger( chan );
			break;
	}
	if( effect > 0 ) update_frequency( chan );
}

static long sequence_row( void ) {
	long song_end, chan_idx, pat_offset;
	long effect, param;
	struct note *note;
	unsigned char *pattern_data;
	song_end = 0;
	if( next_row < 0 ) {
		break_pattern = pattern + 1;
		next_row = 0;
	}
	if( break_pattern >= 0 ) {
		if( break_pattern >= song_length ) break_pattern = next_row = 0;
		if( break_pattern <= pattern ) song_end = 1;
		pattern = break_pattern;
		for( chan_idx = 0; chan_idx < num_channels; chan_idx++ ) channels[ chan_idx ].pl_row = 0;
		break_pattern = -1;
	}
	row = next_row;
	next_row = row + 1;
	if( next_row >= 64 ) next_row = -1;
	pattern_data = pattern_ptr[ sequence[ pattern ] & 0x7F ];
	pat_offset = row * num_channels * 4;
	for( chan_idx = 0; chan_idx < num_channels; chan_idx++ ) {
		note = &channels[ chan_idx ].note;
		note->key  = ( pattern_data[ pat_offset ] & 0xF ) << 8;
		note->key |=   pattern_data[ pat_offset + 1 ];
		note->instrument  = pattern_data[ pat_offset + 2 ] >> 4;
		note->instrument |= pattern_data[ pat_offset ] & 0x10;
		effect = pattern_data[ pat_offset + 2 ] & 0xF;
		param = pattern_data[ pat_offset + 3 ];
		pat_offset += 4;
		if( effect == 0xE ) {
			effect = 0x10 | ( param >> 4 );
			param &= 0xF;
		}
		if( effect == 0 && param > 0 ) effect = 0xE;
		note->effect = effect;
		note->param = param;
		channel_row( &channels[ chan_idx ] );
	}
	return song_end;
}

static long sequence_tick( void ) {
	long song_end, chan_idx;
	song_end = 0;
	if( --tick <= 0 ) {
		tick = speed;
		song_end = sequence_row();
	} else {
		for( chan_idx = 0; chan_idx < num_channels; chan_idx++ )
			channel_tick( &channels[ chan_idx ] );
	}
	return song_end;
}

static void resample( struct channel *chan, short *buf, long offset, long count ) {
	unsigned long epos;
	unsigned long buf_idx = offset << 1;
	unsigned long buf_end = ( offset + count ) << 1;
	unsigned long sidx = chan->sample_idx;
	unsigned long step = chan->step;
	unsigned long llen = instruments[ chan->instrument ].loop_length;
	unsigned long lep1 = instruments[ chan->instrument ].loop_start + llen;
	signed char *sdat = instruments[ chan->instrument ].sample_data;
	/* SmartFOX 2.0.0-rc.19: 'held' is the sample in memory, or 0 when it is
	   read through sample_source. In a trace (micromod_trace_audio) only
	   those are walked; the others are skipped as for buf == 0. */
	signed char *held = sdat;
	const signed char *piece;
	unsigned long pfirst, pend, pcount;
	short ampl = ( buf || ( sample_trace && !held ) ) && !chan->mute ? chan->ampl : 0;
	short lamp = ampl * ( 127 - chan->panning ) >> 5;
	short ramp = ampl * chan->panning >> 5;
	while( buf_idx < buf_end ) {
		if( sidx >= lep1 ) {
			/* Handle loop. */
			if( llen <= FP_ONE ) {
				/* One-shot sample. */
				sidx = lep1;
				break;
			}
			/* Subtract loop-length until within loop points. */
			while( sidx >= lep1 ) sidx -= llen;
		}
		/* Calculate sample position at end. */
		epos = sidx + ( ( buf_end - buf_idx ) >> 1 ) * step;
		/* Most of the cpu time is spent here. */
		if( lamp || ramp ) {
			/* Only mix to end of current loop. */
			if( epos > lep1 ) epos = lep1;
			if( !held ) {
				/* SmartFOX 2.0.0-rc.19: the piece of the sample that holds
				   this position; mix to its end and ask again. The
				   statements that mix are the ones below, unchanged. */
				pfirst = pend = 0;
				piece = sample_source ? sample_source( chan->instrument, sidx >> FP_SHIFT, &pfirst, &pend, sample_trace ) : 0;
				if( !piece || pend <= ( sidx >> FP_SHIFT ) || pfirst > ( sidx >> FP_SHIFT ) ) {
					/* Not read: nothing is mixed in its place. The caller
					   asks micromod_sample_fault() and stops. */
					sample_fault = 1;
					break;
				}
				sdat = (signed char *) piece;
				if( epos > ( pend << FP_SHIFT ) ) epos = pend << FP_SHIFT;
			}
			if( sample_trace ) {
				/* As many steps as the loops below take; nothing is mixed. */
				pcount = sidx < epos ? ( epos - sidx + step - 1 ) / step : 0;
				sidx += pcount * step;
				buf_idx += pcount << 1;
			} else if( lamp && ramp ) {
				/* Mix both channels. */
				while( sidx < epos ) {
					ampl = sdat[ sidx >> FP_SHIFT ];
					buf[ buf_idx++ ] += ampl * lamp >> 2;
					buf[ buf_idx++ ] += ampl * ramp >> 2;
					sidx += step;
				}
			} else {
				/* Only mix one channel. */
				if( ramp ) buf_idx++;
				while( sidx < epos ) {
					buf[ buf_idx ] += sdat[ sidx >> FP_SHIFT ] * ampl;
					buf_idx += 2;
					sidx += step;
				}
				buf_idx &= -2;
			}
		} else {
			/* No need to mix.*/
			buf_idx = buf_end;
			sidx = epos;
		}
	}
	chan->sample_idx = sidx;
}

/*
	Returns a string containing version information.
*/
const char* micromod_get_version( void ) {
	return MICROMOD_VERSION;
}

/*
	Calculate the length in bytes of a module file given the 1084-byte header.
	Returns -1 if the data is not recognised as a module.
*/
static long initialise( signed char *data, unsigned char **patterns, signed char **samples, long sampling_rate );

long micromod_calculate_mod_file_len( signed char *module_header ) {
	long length, numchan, inst_idx;
	numchan = calculate_num_channels( module_header );
	if( numchan <= 0 ) return -1;
	length = 1084 + 4 * numchan * 64 * calculate_num_patterns( module_header );
	for( inst_idx = 1; inst_idx < 32; inst_idx++ )
		length += unsigned_short_big_endian( module_header, inst_idx * 30 + 12 ) * 2;
	return length;
}

/*
	Set the player to play the specified module data.
	The data array must not be less than the length given by micromod_calculate_mod_file_len().
	Returns -1 if the data is not recognised as a module.
	Returns -2 if the sampling rate is less than 8000hz.
*/
long micromod_initialise( signed char *data, long sampling_rate ) {
	signed char *samples[ 32 ];
	long sample_data_offset, inst_idx, pat_idx, numchan;
	numchan = calculate_num_channels( data );
	if( numchan <= 0 ) {
		num_channels = 0;
		return -1;
	}
	for( pat_idx = 0; pat_idx < 128; pat_idx++ )
		pattern_ptr[ pat_idx ] = (unsigned char *) data + 1084 + pat_idx * 64 * numchan * 4;
	sample_data_offset = 1084 + calculate_num_patterns( data ) * 64 * numchan * 4;
	samples[ 0 ] = data;
	for( inst_idx = 1; inst_idx < 32; inst_idx++ ) {
		samples[ inst_idx ] = data + sample_data_offset;
		sample_data_offset += unsigned_short_big_endian( data, inst_idx * 30 + 12 ) * 2;
	}
	return initialise( data, 0, samples, sampling_rate );
}

/*
	SmartFOX 2.0.0-rc.18. As micromod_initialise(), for a module that is held
	in separate blocks: the 1084-byte header, one block of 64 * channels * 4
	bytes per pattern (patterns[ n ] for every pattern number the sequence
	table names), and one block per instrument 1..31 holding its sample
	(samples[ n ]; not looked at for an instrument of length 0, and never
	read when no audio is asked for, as by micromod_calculate_song_duration()).
	The arrays are read here; the blocks must stay until the module is done with.
*/
long micromod_initialise_parts( signed char *header, unsigned char **patterns, signed char **samples, long sampling_rate ) {
	return initialise( header, patterns, samples, sampling_rate );
}

static long initialise( signed char *data, unsigned char **patterns, signed char **samples, long sampling_rate ) {
	struct instrument *inst;
	long inst_idx, pat_idx;
	long sample_length, volume, fine_tune, loop_start, loop_length;
	num_channels = calculate_num_channels( data );
	if( num_channels <= 0 ) {
		num_channels = 0;
		return -1;
	}
	if( sampling_rate < 8000 ) return -2;
	module_data = data;
	sample_rate = sampling_rate;
	sample_source = 0;
	sample_fault = sample_trace = 0;
	song_length = module_data[ 950 ] & 0x7F;
	restart = module_data[ 951 ] & 0x7F;
	if( restart >= song_length ) restart = 0;
	sequence = (unsigned char *) module_data + 952;
	num_patterns = calculate_num_patterns( module_data );
	if( patterns )
		for( pat_idx = 0; pat_idx < 128; pat_idx++ )
			pattern_ptr[ pat_idx ] = pat_idx < num_patterns ? patterns[ pat_idx ] : 0;
	for( inst_idx = 1; inst_idx < 32; inst_idx++ ) {
		inst = &instruments[ inst_idx ];
		sample_length = unsigned_short_big_endian( module_data, inst_idx * 30 + 12 ) * 2;
		fine_tune = module_data[ inst_idx * 30 + 14 ] & 0xF;
		inst->fine_tune = ( fine_tune & 0x7 ) - ( fine_tune & 0x8 ) + 8;
		volume = module_data[ inst_idx * 30 + 15 ] & 0x7F;
		inst->volume = volume > 64 ? 64 : volume;
		loop_start = unsigned_short_big_endian( module_data, inst_idx * 30 + 16 ) * 2;
		loop_length = unsigned_short_big_endian( module_data, inst_idx * 30 + 18 ) * 2;
		if( loop_start + loop_length > sample_length ) {
			if( loop_start / 2 + loop_length <= sample_length ) {
				/* Some old modules have loop start in bytes. */
				loop_start = loop_start / 2;
			} else {
				loop_length = sample_length - loop_start;
			}
		}
		if( loop_length < 4 ) {
			loop_start = sample_length;
			loop_length = 0;
		}
		inst->loop_start = loop_start << FP_SHIFT;
		inst->loop_length = loop_length << FP_SHIFT;
		inst->sample_data = samples[ inst_idx ];
	}
	c2_rate = ( num_channels > 4 ) ? 8363 : 8287;
	gain = ( num_channels > 4 ) ? 32 : 64;
	micromod_mute_channel( -1 );
	micromod_set_position( 0 );
	return 0;
}

/*
	Obtains song and instrument names from the module.
	The song name is returned as instrument 0.
	The name is copied into the location pointed to by string,
	and is at most 23 characters long, including the trailing null.
*/
void micromod_get_string( long instrument, char *string ) {
	long index, offset, length, character;
	if( num_channels <= 0 ) {
		string[ 0 ] = 0;
		return;
	}
	offset = 0;
	length = 20;
	if( instrument > 0 && instrument < 32 ) {
		offset = ( instrument - 1 ) * 30 + 20;
		length = 22;
	}
	for( index = 0; index < length; index++ ) {
		character = module_data[ offset + index ];
		if( character < 32 || character > 126 ) character = ' ';
		string[ index ] = character;
	}
	string[ length ] = 0;
}

/*
	Returns the total song duration in samples at the current sampling rate.
	SmartFOX 2.0.0-rc.20: a song can go round for ever (pattern loops on two
	channels that restart each other), and the count of one that does never
	came back. Now -1 is returned when the song has no end within 'most'
	samples. 'stop', when not 0, is called every 32 ticks of the song; when it
	returns non-zero the count ends there with -2.
*/
long micromod_calculate_song_duration( long most, long ( *stop )( void ) ) {
	long duration, song_end, ticks;
	duration = 0;
	if( num_channels > 0 ) {
		micromod_set_position( 0 );
		song_end = ticks = 0;
		while( !song_end ) {
			if( tick_len > most - duration ) {
				duration = -1;
				break;
			}
			duration += tick_len;
			if( stop && ( ++ticks & 31 ) == 0 && stop() ) {
				duration = -2;
				break;
			}
			song_end = sequence_tick();
		}
		micromod_set_position( 0 );
	}
	return duration;
}

/*
	Jump directly to a specific pattern in the sequence.
*/
void micromod_set_position( long pos ) {
	long chan_idx;
	struct channel *chan;
	if( num_channels <= 0 ) return; 
	if( pos >= song_length ) pos = 0;
	break_pattern = pos;
	next_row = 0;
	tick = 1;
	speed = 6;
	set_tempo( 125 );
	pl_count = pl_channel = -1;
	random_seed = 0xABCDEF;
	for( chan_idx = 0; chan_idx < num_channels; chan_idx++ ) {
		chan = &channels[ chan_idx ];
		chan->id = chan_idx;
		chan->instrument = chan->assigned = 0;
		chan->volume = 0;
		switch( chan_idx & 0x3 ) {
			case 0: case 3: chan->panning = 0; break;
			case 1: case 2: chan->panning = 127; break;
		}
	}
	sequence_tick();
	tick_offset = 0;
}

/*
	Mute the specified channel.
	If channel is negative, un-mute all channels.
	Returns the number of channels.
*/
long micromod_mute_channel( long channel ) {
	long chan_idx;
	if( channel < 0 ) {
		for( chan_idx = 0; chan_idx < num_channels; chan_idx++ ) {
			channels[ chan_idx ].mute = 0;
		}
	} else if( channel < num_channels ) {
		channels[ channel ].mute = 1;
	}
	return num_channels;
}

/*
	Set the playback gain.
	For 4-channel modules, a value of 64 can be used without distortion.
	For 8-channel modules, a value of 32 or less is recommended.
*/
void micromod_set_gain( long value ) {
	gain = value;
}

/*
	Calculate the specified number of samples of audio.
	If output pointer is zero, the replay will quickly skip count samples.
	The output buffer should be cleared with zeroes.
*/
void micromod_get_audio( short *output_buffer, long count ) {
	long offset, remain, chan_idx;
	if( num_channels <= 0 ) return;
	offset = 0;
	while( count > 0 ) {
		remain = tick_len - tick_offset;
		if( remain > count ) remain = count;
		for( chan_idx = 0; chan_idx < num_channels; chan_idx++ ) {
			resample( &channels[ chan_idx ], output_buffer, offset, remain );
		}
		tick_offset += remain;
		if( tick_offset == tick_len ) {
			sequence_tick();
			tick_offset = 0;
		}
		offset += remain;
		count -= remain;
	}
}

/*
	SmartFOX 2.0.0-rc.19. Samples that are not in memory: an instrument given
	as samples[ n ] == 0 to micromod_initialise_parts() is read through
	'source' while it is mixed. Set after micromod_initialise_parts(), which
	clears it.
*/
void micromod_set_sample_source( micromod_sample_source *source ) {
	sample_source = source;
	sample_fault = 0;
}

/*
	SmartFOX 2.0.0-rc.19. Not zero once a piece of a sample was not given
	by the source: from then on what micromod_get_audio() made is not the
	song, and the caller stops.
*/
long micromod_sample_fault( void ) {
	return sample_fault;
}

/*
	SmartFOX 2.0.0-rc.19. As micromod_get_audio() for 'count' samples, but
	nothing is mixed: the source is asked (with trace not zero) for exactly
	the pieces that mixing those samples asks for, in the same order, and
	the replay moves on as it does when it plays.
*/
void micromod_trace_audio( long count ) {
	sample_trace = 1;
	micromod_get_audio( 0, count );
	sample_trace = 0;
}
