#pragma once
#include "api.h"

// One HTTP connection as a byte-in, byte-out state machine: feed() takes
// what the socket received, pull() gives what to send. One request per
// connection. The firmware (src/web.cpp) and the host test server drive the
// same code.
class HttpConn {
public:
  HttpConn(FoxApi &api, const HttpPolicy &policy) : _api(api), _policy(policy) {}
  ~HttpConn() { closed(); }

  void feed(const uint8_t *data, size_t n);
  size_t pull(uint8_t *out, size_t max);
  bool replying() const { return _st == ST_REPLY; }
  bool done() const { return _st == ST_DONE; }
  bool uploading() const { return _st == ST_UPLOAD; }
  // The socket closed or timed out: drop a half-finished upload or download.
  void closed();

private:
  enum St { ST_HEAD, ST_BODY, ST_UPLOAD, ST_REPLY, ST_DONE };
  FoxApi &_api;
  const HttpPolicy &_policy;
  St _st = ST_HEAD;
  char *_head = nullptr;
  size_t _headLen = 0;
  HttpRequest _req;
  String _body;
  long _left = 0;
  ApiReply _reply;
  String _out;      // status line and headers
  size_t _outOff = 0;
  size_t _bodyOff = 0;
  bool _noBody = false;
  bool _streamOpen = false;

  void startReply();
  void fail(int code, const String &why);
  void toAddress();
};
