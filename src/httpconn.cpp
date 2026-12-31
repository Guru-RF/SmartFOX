#include "httpconn.h"
#include <stdlib.h>
#include <string.h>

void HttpConn::fail(int code, const String &why) {
  FoxApi::errorReply(_reply, code, why);
  startReply();
}

// Addressed to the fox's name: on to its address. Nothing of what was asked goes with
// it, and nothing else of the fox is in the answer. (302: a browser that sent a change
// asks for the page there, it does not send the change again as with 307 or 308.)
void HttpConn::toAddress() {
  _reply = ApiReply();
  _reply.code = 302;
  _reply.type = nullptr;
  _reply.extra = "Location: " HTTP_ADDRESS_URL "\r\n";
  startReply();
}

void HttpConn::startReply() {
  free(_head);
  _head = nullptr;
  _body = String();
  size_t len = _reply.stream ? _reply.streamLen : (_reply.blob ? _reply.blobLen : _reply.body.length());
  _streamOpen = _reply.stream;
  _noBody = (_req.method == "HEAD") || _reply.code == 304;
  _out = "HTTP/1.1 ";
  _out += String((long)_reply.code);
  _out += ' ';
  _out += httpStatusText(_reply.code);
  _out += "\r\n";
  if (_reply.type && _reply.code != 304) {
    _out += "Content-Type: ";
    _out += _reply.type;
    _out += "\r\n";
  }
  if (_reply.code != 304) {
    _out += "Content-Length: ";
    _out += String((unsigned long)len);
    _out += "\r\n";
  }
  _out += _reply.extra;
  // Nothing is to be kept by the browser, except a reply that says itself
  // how long it may be (the tab icon).
  if (_reply.extra.indexOf("Cache-Control:") < 0)
    _out += "Cache-Control: no-store\r\n";
  _out += "X-Content-Type-Options: nosniff\r\n"
          "X-Frame-Options: DENY\r\n"
          "Referrer-Policy: no-referrer\r\n"
          "Cross-Origin-Resource-Policy: same-origin\r\n"
          "Connection: close\r\n\r\n";
  _outOff = 0;
  _bodyOff = 0;
  _st = ST_REPLY;
}

void HttpConn::feed(const uint8_t *data, size_t n) {
  while (n > 0) {
    switch (_st) {
    case ST_HEAD: {
      if (!_head) {
        _head = (char *)malloc(HTTP_HEAD_MAX);
        if (!_head) {
          fail(503, "out of memory");
          return;
        }
        _headLen = 0;
      }
      size_t room = HTTP_HEAD_MAX - _headLen;
      size_t take = n < room ? n : room;
      memcpy(_head + _headLen, data, take);
      _headLen += take;
      size_t headBytes = 0;
      HttpParse pr = httpParseHead(_head, _headLen, _req, headBytes);
      if (pr == HTTP_MORE) {
        data += take;
        n -= take;
        break;
      }
      if (pr == HTTP_BAD) {
        fail(400, "bad request");
        return;
      }
      if (pr == HTTP_TOO_LARGE) {
        fail(431, "request headers too large");
        return;
      }
      // Bytes of this call that belong to the body.
      size_t before = _headLen - take;
      size_t usedNow = headBytes - before;
      data += usedNow;
      n -= usedNow;
      String why;
      int code = httpCheck(_req, _policy, why);
      if (code)
        _api.refusedAtDoor(_req);
      if (code == 302) {
        toAddress();
        return;
      }
      if (code) {
        fail(code, why);
        return;
      }
      ApiBody mode = _api.begin(_req, _reply);
      _left = _req.contentLength > 0 ? _req.contentLength : 0;
      if (mode == API_NO_BODY || mode == API_REFUSED) {
        startReply();
        return;
      }
      if (mode == API_BUFFER) {
        _st = ST_BODY;
        _body = "";
        _body.reserve((unsigned)_left + 1);
        if (_left == 0) {
          _api.finish(_req, _body, _reply);
          startReply();
          return;
        }
      } else {
        _st = ST_UPLOAD;
        free(_head);
        _head = nullptr;
      }
      break;
    }
    case ST_BODY: {
      size_t take = n < (size_t)_left ? n : (size_t)_left;
      for (size_t i = 0; i < take; i++)
        _body += (char)data[i];
      _left -= (long)take;
      data += take;
      n -= take;
      if (_left == 0) {
        _api.finish(_req, _body, _reply);
        startReply();
        return;
      }
      break;
    }
    case ST_UPLOAD: {
      size_t take = n < (size_t)_left ? n : (size_t)_left;
      if (!_api.uploadData(data, take, _reply)) {
        startReply();
        return;
      }
      _left -= (long)take;
      data += take;
      n -= take;
      if (_left == 0) {
        _api.uploadEnd(_reply);
        startReply();
        return;
      }
      break;
    }
    default:
      return; // replying: whatever else arrives is dropped
    }
  }
}

size_t HttpConn::pull(uint8_t *out, size_t max) {
  if (_st != ST_REPLY)
    return 0;
  size_t n = 0;
  if (_outOff < _out.length()) {
    n = _out.length() - _outOff;
    if (n > max)
      n = max;
    memcpy(out, _out.c_str() + _outOff, n);
    _outOff += n;
    return n;
  }
  if (!_noBody) {
    if (_reply.stream) {
      if (_bodyOff < _reply.streamLen) {
        size_t want = _reply.streamLen - _bodyOff;
        if (want > max)
          want = max;
        int got = _streamOpen ? _api.streamRead(out, want) : -1;
        if (got > 0) {
          _bodyOff += (size_t)got;
          return (size_t)got;
        }
        // The file ended early: close, the browser sees a short body.
      }
    } else {
      const uint8_t *src = _reply.blob ? _reply.blob : (const uint8_t *)_reply.body.c_str();
      size_t len = _reply.blob ? _reply.blobLen : _reply.body.length();
      if (_bodyOff < len) {
        n = len - _bodyOff;
        if (n > max)
          n = max;
        memcpy(out, src + _bodyOff, n);
        _bodyOff += n;
        return n;
      }
    }
  }
  if (_streamOpen) {
    _api.streamDone();
    _streamOpen = false;
  }
  _st = ST_DONE;
  return 0;
}

void HttpConn::closed() {
  if (_st == ST_UPLOAD)
    _api.uploadAbort();
  if (_streamOpen) {
    _api.streamDone();
    _streamOpen = false;
  }
  free(_head);
  _head = nullptr;
  _st = ST_DONE;
}
