#pragma once

// Start-up only, right after the drive is mounted and before anything is
// written to it: tells the flash layer which sectors of the drive are free.
// Writes to no file, and to nothing a file leads to.
void storageHandBackFree();

// Start-up only, before anything is deleted: a file that has two names in this
// folder ("" or "/presets"), because the power failed while it was given another
// one, keeps one of them. What is in it stays.
void storageEndRenames(const char *folder);
