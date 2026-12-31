#pragma once
#include <Arduino.h>

// The HTTP server on the USB network link: sockets in, src/httpconn.cpp and
// src/api.cpp do the rest.
void webBegin();
void webTick();
int webClients();
