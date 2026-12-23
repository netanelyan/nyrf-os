#ifndef NYRF_HTTPD_H
#define NYRF_HTTPD_H

#include <stddef.h>
#include <stdint.h>

/* A folder shared over HTTP, to browse, download and upload from another
 * computer (kernel/net/httpd.c). `serve` in the shell starts and stops it. */

int  httpd_start(const char *folder, uint16_t port, char *err, size_t cap); /* 0, or -1 and why */
void httpd_stop(void);
int  httpd_status(char *folder, size_t cap, uint16_t *port, uint64_t *requests); /* 1 while sharing */

#endif /* NYRF_HTTPD_H */
