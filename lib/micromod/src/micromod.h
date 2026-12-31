
/*
	Returns a string containing version information.
*/
const char *micromod_get_version( void );

/*
	Calculate the length in bytes of a module file given the 1084-byte header.
	Returns -1 if the data is not recognised as a module.
*/
long micromod_calculate_mod_file_len( signed char *module_header );

/*
	Set the player to play the specified module data.
	The data array must not be less than the length given by micromod_calculate_mod_file_len().
	Returns -1 if the data is not recognised as a module.
	Returns -2 if the sampling rate is less than 8000hz.
*/
long micromod_initialise( signed char *data, long sampling_rate );

/*
	SmartFOX 2.0.0-rc.18: as micromod_initialise(), for a module held in
	separate blocks. header: the first 1084 bytes. patterns[ n ]: the
	64 * channels * 4 bytes of pattern n. samples[ n ]: the sample of
	instrument n (1..31). See micromod.c.
*/
long micromod_initialise_parts( signed char *header, unsigned char **patterns, signed char **samples, long sampling_rate );

/*
	Obtains song and instrument names from the module.
	The song name is returned as instrument 0.
	The name is copied into the location pointed to by string,
	and is at most 23 characters long, including the trailing null.
*/
void micromod_get_string( long instrument, char *string );

/*
	Returns the total song duration in samples at the current sampling rate.
	SmartFOX 2.0.0-rc.20: -1 when the song has no end within 'most' samples
	(it may go round for ever). 'stop' may be 0; it is called every 32 ticks
	of the song, and when it returns non-zero the count ends with -2.
*/
long micromod_calculate_song_duration( long most, long ( *stop )( void ) );

/*
	Jump directly to a specific pattern in the sequence.
*/
void micromod_set_position( long pos );

/*
	Mute the specified channel.
	If channel is negative, un-mute all channels.
	Returns the number of channels.
*/
long micromod_mute_channel( long channel );

/*
	Set the playback gain.
	For 4-channel modules, a value of 64 can be used without distortion.
	For 8-channel modules, a value of 32 or less is recommended.
*/
void micromod_set_gain( long value );

/*
	Calculate the specified number of stereo samples of audio.
	Output buffer must be zeroed.
*/
void micromod_get_audio( short *output_buffer, long count );

/*
	SmartFOX 2.0.0-rc.19: samples that are not in memory. An instrument
	whose samples[ n ] is 0 in micromod_initialise_parts() is read, while
	it is mixed, through a function of this type. It returns a pointer p
	such that p[ i ] is byte i of the sample of instrument 'instrument' for
	*first <= i < *end, with *first <= index < *end (p itself need not point
	into memory; only those p[ i ] are read), valid until it is called
	again; or 0 when the bytes cannot be had. 'trace' is not zero in
	micromod_trace_audio(): no byte is then read.
*/
typedef const signed char *micromod_sample_source( long instrument, unsigned long index, unsigned long *first, unsigned long *end, long trace );
void micromod_set_sample_source( micromod_sample_source *source );
long micromod_sample_fault( void );
void micromod_trace_audio( long count );
