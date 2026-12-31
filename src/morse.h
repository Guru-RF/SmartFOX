#pragma once

// Morse code for one character ('.' and '-'), or nullptr when the character
// has none. Lower case is accepted. A space is a word gap, not a character.
const char *morseFor(char c);

// Duration of text in dit units, as the keyer sends it: after every element
// one dit, after every character two more, a space six more.
long morseUnits(const char *text);

// True when at least one character of the text has a Morse code: there is an
// element to send. Not so for "", " " and "+".
bool morseSends(const char *text);
