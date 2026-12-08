#ifndef OPENOS_HTTP_H
#define OPENOS_HTTP_H

#include <stdint.h>

// Shared HTTP client (extracted from getspgk so the News app and any
// future updater can use it too). One server at a time.

#define HTTP_MAX 8192

int      http_set_server(uint32_t ip, uint16_t port);
void     http_net_forget(void);         // next request re-brings-up the network
uint32_t http_server_ip(void);
uint16_t http_server_port(void);

// bring up NIC + DHCP + ARP to the server (prints progress to the
// active console); 0 = ready
int http_ensure_net(void);

// GET path from the server; returns body length, -1 network failure,
// -2 the server answered but not with 200
int http_get(const char *path, uint8_t *body, uint32_t max);

// GET a full URL ("example.com/", "10.0.2.2:8080/index", "http://..." ok):
// names are resolved with DNS first. Same return codes as http_get.
int http_get_url(const char *url, uint8_t *body, uint32_t max);

// POST "text=..." to our own server; returns the reply body (the server
// answers with the refreshed page)
int http_post(const char *path, const char *text,
              uint8_t *out, uint32_t max);

// POST an encoded form body ("a=b&c=d") to our own server
int http_post_form(const char *path, const char *body, uint8_t *out,
                   uint32_t max);

#endif
