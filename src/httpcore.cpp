#include "httpcore.h"
#include "version.h"
#include <string.h>
#include <strings.h>

static bool headerIs(const char *line, size_t n, const char *name, String &value) {
  size_t k = strlen(name);
  if (n <= k || strncasecmp(line, name, k) != 0 || line[k] != ':')
    return false;
  size_t i = k + 1;
  while (i < n && (line[i] == ' ' || line[i] == '\t'))
    i++;
  size_t e = n;
  while (e > i && (line[e - 1] == ' ' || line[e - 1] == '\t'))
    e--;
  value = "";
  for (size_t j = i; j < e; j++)
    value += line[j];
  return true;
}

HttpParse httpParseHead(const char *buf, size_t len, HttpRequest &req, size_t &headLen) {
  // find the blank line
  size_t end = 0;
  bool found = false;
  for (size_t i = 0; i + 3 < len; i++) {
    if (buf[i] == '\r' && buf[i + 1] == '\n' && buf[i + 2] == '\r' && buf[i + 3] == '\n') {
      end = i;
      found = true;
      break;
    }
  }
  if (!found)
    return len >= HTTP_HEAD_MAX ? HTTP_TOO_LARGE : HTTP_MORE;
  if (end + 4 > HTTP_HEAD_MAX)
    return HTTP_TOO_LARGE;
  headLen = end + 4;
  for (size_t i = 0; i < end; i++)
    if (buf[i] == 0)
      return HTTP_BAD;

  // request line
  size_t lineEnd = 0;
  while (lineEnd < end && buf[lineEnd] != '\r')
    lineEnd++;
  size_t sp1 = 0;
  while (sp1 < lineEnd && buf[sp1] != ' ')
    sp1++;
  size_t sp2 = sp1 + 1;
  while (sp2 < lineEnd && buf[sp2] != ' ')
    sp2++;
  if (sp1 == 0 || sp1 >= lineEnd || sp2 >= lineEnd || sp1 > 8)
    return HTTP_BAD;
  if (strncmp(buf + sp2 + 1, "HTTP/1.", 7) != 0)
    return HTTP_BAD;
  req.method = "";
  for (size_t i = 0; i < sp1; i++)
    req.method += buf[i];
  req.path = "";
  req.query = "";
  bool inQuery = false;
  for (size_t i = sp1 + 1; i < sp2; i++) {
    if (!inQuery && buf[i] == '?') {
      inQuery = true;
      continue;
    }
    if (inQuery)
      req.query += buf[i];
    else
      req.path += buf[i];
  }

  // headers
  int contentLengths = 0;
  size_t pos = lineEnd + 2;
  while (pos < end) {
    size_t e = pos;
    while (e < end && buf[e] != '\r')
      e++;
    const char *line = buf + pos;
    size_t n = e - pos;
    String v;
    if (headerIs(line, n, "Host", v))
      req.host = v;
    else if (headerIs(line, n, "Origin", v)) {
      req.origin = v;
      req.hasOrigin = true;
    } else if (headerIs(line, n, "Sec-Fetch-Site", v))
      req.fetchSite = v;
    else if (headerIs(line, n, "X-Fox-Token", v))
      req.token = v;
    else if (headerIs(line, n, "If-None-Match", v))
      req.ifNoneMatch = v;
    else if (headerIs(line, n, "Transfer-Encoding", v))
      req.chunked = true;
    else if (headerIs(line, n, "Content-Length", v)) {
      contentLengths++;
      if (v.length() == 0 || v.length() > 9)
        return HTTP_BAD;
      long cl = 0;
      for (int i = 0; i < (int)v.length(); i++) {
        char c = v.charAt(i);
        if (c < '0' || c > '9')
          return HTTP_BAD;
        cl = cl * 10 + (c - '0');
      }
      req.contentLength = cl;
    }
    pos = e + 2;
  }
  if (contentLengths > 1)
    return HTTP_BAD;
  return HTTP_OK;
}

const char *httpBandName(bool is80) { return is80 ? SMARTFOX_MDNS_NAME_80M : SMARTFOX_MDNS_NAME_2M; }

void httpPolicyHosts(HttpPolicy &p, bool is80) {
  p.hosts.clear();
  p.hosts.push_back(SMARTFOX_IP_STR);
  p.name = String(httpBandName(is80)) + ".local";
}

// With or without the port.
static bool isHost(const String &hostIn, const String &name, const HttpPolicy &p) {
  String h = hostIn;
  h.toLowerCase();
  return h == name || h == name + ":" + String((long)p.port);
}

static bool hostAllowed(const String &host, const HttpPolicy &p) {
  for (size_t i = 0; i < p.hosts.size(); i++)
    if (isHost(host, p.hosts[i], p))
      return true;
  return false;
}

int httpCheck(const HttpRequest &req, const HttpPolicy &p, String &why) {
  const String &m = req.method;
  bool read = (m == "GET" || m == "HEAD");
  bool change = (m == "POST" || m == "PUT" || m == "DELETE");
  if (!read && !change) {
    why = "method not allowed";
    return 405;
  }
  // The fox's own name is good for one thing: to get to its address.
  if (p.name.length() && isHost(req.host, p.name, p)) {
    why = "this fox is at " HTTP_ADDRESS_URL;
    return 302;
  }
  // A page on another site that makes the browser resolve its own name to
  // the fox's address still sends its own name here.
  if (!hostAllowed(req.host, p)) {
    why = "this fox answers to its own address only";
    return 403;
  }
  if (req.hasOrigin) {
    String o = req.origin;
    o.toLowerCase();
    if (!o.startsWith("http://") || !hostAllowed(o.substring(7), p)) {
      why = "requests from other sites are refused";
      return 403;
    }
  }
  // A link to the page from the manual or another site is fine: the page
  // itself holds nothing. Everything under /api is same-origin only.
  bool page = read && (req.path == "/" || req.path == "/index.html");
  if (!page && req.fetchSite.length() && req.fetchSite != "same-origin" && req.fetchSite != "none") {
    why = "requests from other sites are refused";
    return 403;
  }
  if (req.path.length() == 0 || req.path.charAt(0) != '/' || req.path.length() > 64) {
    why = "bad path";
    return 400;
  }
  for (int i = 0; i < (int)req.path.length(); i++) {
    char c = req.path.charAt(i);
    bool ok = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') ||
              c == '/' || c == '_' || c == '-' || c == '.';
    if (!ok) {
      why = "bad path";
      return 400;
    }
  }
  if (req.path.indexOf("..") >= 0 || req.path.indexOf("//") >= 0) {
    why = "bad path";
    return 400;
  }
  if (req.chunked) {
    why = "send a Content-Length";
    return 411;
  }
  if (change) {
    if (p.token.length() == 0 || req.token != p.token) {
      why = "reload the page: this request does not carry the fox's session token";
      return 403;
    }
    if (m != "DELETE" && req.contentLength < 0) {
      why = "send a Content-Length";
      return 411;
    }
  } else if (req.contentLength > 0) {
    why = "no body expected";
    return 400;
  }
  return 0;
}

static int hexval(char c) {
  if (c >= '0' && c <= '9') return c - '0';
  if (c >= 'a' && c <= 'f') return c - 'a' + 10;
  if (c >= 'A' && c <= 'F') return c - 'A' + 10;
  return -1;
}

bool formValue(const String &body, const char *key, String &out) {
  size_t klen = strlen(key);
  int pos = 0;
  int n = (int)body.length();
  while (pos < n) {
    int amp = body.indexOf('&', pos);
    if (amp < 0)
      amp = n;
    int eq = body.indexOf('=', pos);
    if (eq >= 0 && eq < amp && (size_t)(eq - pos) == klen &&
        strncmp(body.c_str() + pos, key, klen) == 0) {
      out = "";
      for (int i = eq + 1; i < amp; i++) {
        char c = body.charAt(i);
        if (c == '+')
          out += ' ';
        else if (c == '%' && i + 2 < amp && hexval(body.charAt(i + 1)) >= 0 && hexval(body.charAt(i + 2)) >= 0) {
          out += (char)(hexval(body.charAt(i + 1)) * 16 + hexval(body.charAt(i + 2)));
          i += 2;
        } else
          out += c;
      }
      return true;
    }
    pos = amp + 1;
  }
  return false;
}

const char *httpStatusText(int code) {
  switch (code) {
  case 200: return "OK";
  case 302: return "Found";
  case 304: return "Not Modified";
  case 400: return "Bad Request";
  case 403: return "Forbidden";
  case 404: return "Not Found";
  case 405: return "Method Not Allowed";
  case 409: return "Conflict";
  case 411: return "Length Required";
  case 413: return "Content Too Large";
  case 422: return "Unprocessable Content";
  case 431: return "Request Header Fields Too Large";
  case 503: return "Service Unavailable";
  case 507: return "Insufficient Storage";
  default: return "Error";
  }
}
