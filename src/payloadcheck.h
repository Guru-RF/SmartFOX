#pragma once
#include "config.h"

// One payload line, as the fox would run it.
struct PayloadStep {
  int line;      // 1-based line of the payload text
  String text;   // the command
  String kind;   // cw | wait | audio | file | radio | loop | skip | error
  long ms;       // one execution; -1 = depends on a file
  bool rf;       // the carrier is on during this step (as far as can be told)
};

struct PayloadPlan {
  std::vector<PayloadStep> steps;
  long totalMs;      // one pass, loops expanded; file playback not included
  bool hasUnknown;   // a step whose duration depends on a file
  long cwMs;         // of totalMs: CW keying
  bool sendsId;      // the payload itself sends the callsign
  String missing;    // the first audio file a step names that is not on the fox ("": none, or no file list)
};

// Checks a payload for a band and works out how long one pass takes.
// Problems are appended to issues with key "payload:<line>".
void payloadAnalyze(const Config &c, BandMode band, PayloadPlan &plan, ConfigIssues &issues,
                    const std::vector<String> *files = nullptr);

void payloadPlanToJson(const PayloadPlan &plan, String &out);

bool payloadMorseKnown(char c);
