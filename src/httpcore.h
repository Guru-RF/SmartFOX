#pragma once
#include "version.h"
#include <Arduino.h>
#include <vector>

// HTTP request parsing and the rules every request has to pass. Pure logic,
// shared by the firmware and the host tests.

static const size_t HTTP_HEAD_MAX = 2048;

struct HttpRequest {
  String method;
  String path;
  String query;
  String host;
  String origin;
  String fetchSite;
  String token;
  String ifNoneMatch;
  long contentLength = -1;
  bool hasOrigin = false;
  bool chunked = false;
};

enum HttpParse { HTTP_MORE, HTTP_OK, HTTP_BAD, HTTP_TOO_LARGE };

// Parses the request line and headers once the blank line has arrived.
// headLen = bytes up to and including the blank line.
HttpParse httpParseHead(const char *buf, size_t len, HttpRequest &req, size_t &headLen);

struct HttpPolicy {
  // What the page and the API are served under, lower case, without port: the
  // fox's address and nothing else (2.0.0-rc.20). A ".local" name is looked up by
  // asking the network, and any machine there can answer: first with its own
  // address, for a page of its own, and then with the fox's. To the browser that
  // page and the fox were one site, and it could read the session token.
  std::vector<String> hosts;
  // The fox's mDNS name, lower case, without port: "smartfox-2m.local". A request
  // for it is sent on to the address (httpCheck: 302) and gets nothing else.
  String name;
  // Port accepted in Host and Origin besides the default one.
  int port = 80;
  String token; // required on every request that changes something
};

// The fox's mDNS host name for its band, without ".local".
const char *httpBandName(bool is80);
// The fox's address, and the name of its own band to send on from. Never the other
// band's name.
void httpPolicyHosts(HttpPolicy &policy, bool is80);

// 0 when the request may be handled, else the status code to answer with.
// why = text for the error body. 302: it is addressed to the fox's name. The
// answer to that is HTTP_ADDRESS_URL, whatever it asks for.
#define HTTP_ADDRESS_URL "http://" SMARTFOX_IP_STR "/"
int httpCheck(const HttpRequest &req, const HttpPolicy &policy, String &why);

// Value of key in an application/x-www-form-urlencoded body.
bool formValue(const String &body, const char *key, String &out);

const char *httpStatusText(int code);
