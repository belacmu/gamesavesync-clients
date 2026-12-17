// Force-included into sslhttp.cpp only: the console's address lookup and sockets go through the simulator's rules.
#pragma once
#include <netdb.h>
#include <sys/socket.h>
int vs_getaddrinfo(const char *host, const char *service, const struct addrinfo *hints, struct addrinfo **res);
int vs_connect(int fd, const struct sockaddr *addr, socklen_t len);
#define getaddrinfo vs_getaddrinfo
#define connect vs_connect
