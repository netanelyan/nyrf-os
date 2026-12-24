/* The browser's cookie jar (kernel/web/cookie.c), as RFC 6265 has it.
 *
 * Every request Web makes - the page, its style sheets, its pictures, each
 * hop of a redirect - asks the jar what to send (cookie_header) and gives it
 * what came back (cookie_store, once per Set-Cookie). A cookie belongs to a
 * host, or to a domain and the hosts under it, and to a path; it may be
 * Secure (only over TLS), HttpOnly (never seen by a page's script), and
 * SameSite, treated simply: Strict and Lax ones are not sent with a
 * picture or a style sheet another site's page asks for, Strict ones not
 * with a navigation from another site either.
 *
 * Cookies with an expiry outlive the session, in ~/.config/web/cookies; the
 * rest are kept in memory only. Safe to call from any kernel task. */
#ifndef NYRF_COOKIE_H
#define NYRF_COOKIE_H

#include <stddef.h>

/* What a request is, for SameSite. */
#define COOKIE_SUBRESOURCE 0 /* a picture, a style sheet, a script's fetch */
#define COOKIE_NAVIGATION  1 /* the page itself: a link followed, a form sent, an address typed */

/* The Cookie header's value for a request to url ("a=1; b=2"), into out:
 * its length, 0 if there is nothing to send. site is the address of the
 * page the request is for (NULL: none, as for an address typed). */
size_t cookie_header(const char *url, const char *site, int kind, char *out, size_t cap);

/* One Set-Cookie header's value, from the response to a request for url. */
void cookie_store(const char *url, const char *site, const char *set_cookie);

/* document.cookie, for the script engine: the cookies a page at url sees
 * ("a=1; b=2"), HttpOnly ones left out. Its length. */
size_t cookie_get_for(const char *url, char *out, size_t cap);
/* document.cookie = s: one cookie, as a Set-Cookie value, from a page's
 * script. It cannot set or replace an HttpOnly cookie. */
void cookie_set_from_script(const char *url, const char *s);

/* The ones kept that have expired forgotten, and what changed written to
 * the file. The fetching code calls it after each response. */
void cookie_flush(void);

/* For about:cookies and Settings. */
int  cookie_count(void);
/* The i-th cookie, as text: "domain path name=value [flags]". 0 past the end. */
int  cookie_describe(int i, char *out, size_t cap);
/* Every cookie of a host and the domains above it, or all of them (NULL). */
void cookie_clear(const char *host);

#endif /* NYRF_COOKIE_H */
