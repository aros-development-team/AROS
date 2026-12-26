/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.
*/

#ifndef NETMIDI_DISCOVERY_H
#define NETMIDI_DISCOVERY_H

#include <stddef.h>
#include <stdint.h>

#include <dnssd/dnssd.h>

/* Our name on the network, through the system's mDNS service:
 * dnssd.library and mdnsd. We hold no socket on port 5353 and answer no
 * question ourselves; the service does, for every program on the machine.
 * Where there is no such service nothing is advertised and the calls say
 * so. */

#define NETMIDI_DISCOVERY_SERVICES 2
#define NETMIDI_DISCOVERY_NAME 64   /* one DNS label and its end */
#define NETMIDI_DISCOVERY_TYPE 32
#define NETMIDI_DISCOVERY_TEXT 256
#define NETMIDI_DISCOVERY_BROWSES 2
#define NETMIDI_DISCOVERY_ENDPOINT 99   /* a UMP Endpoint Name, 98 bytes,
                                           and its end (M2-124-UM 4.4) */
#define NETMIDI_DISCOVERY_FOLLOW 8      /* instances a search follows at a
                                           time; others are resolved */
#define NETMIDI_DISCOVERY_RESOLVE 2     /* once, so many at a time, and
                                           followed when there is room. A
                                           search is a find of 1 + 8 + 2
                                           operations: with the
                                           registrations, 2 + 2 x 11 = 24,
                                           the DNSSD_SESSION_OPERATIONS a
                                           session can always have
                                           (discovery.c checks it) */

#define NETMIDI_DISCOVERY_ADDRESSES 4

/* A service instance someone else advertises, as it came, changed or
 * went. */
struct netmidi_discovered {
    char name[64];
    uint32_t address;               /* its first IPv4, host order; 0 when
                                       it has none */
    int address_count;              /* every address it has, IPv4 first,
                                       each with the interface it was
                                       learned on */
    struct DNSSDAddress addresses[NETMIDI_DISCOVERY_ADDRESSES];
    uint16_t port;
    int present;                    /* 1 it is there, 0 it left */
    int browse;                     /* which search found it: what
                                       netmidi_discovery_browse returned */
    char endpoint[NETMIDI_DISCOVERY_ENDPOINT];  /* the UMPEndpointName of
                                                   its text record, or
                                                   empty */
};

struct netmidi_discovery {
    void *library;                  /* dnssd.library, opened */
    void *session;                  /* our session with mdnsd, or NULL */
    void *port;                     /* where mdnsd tells of events */
    uint32_t incarnation;           /* the mdnsd that has the session */
    struct {
        char name[NETMIDI_DISCOVERY_NAME];
        char type[NETMIDI_DISCOVERY_TYPE];
        uint16_t port;
        uint8_t txt[NETMIDI_DISCOVERY_TEXT];    /* its TXT data */
        size_t txt_length;                      /* 0: none */
        uint32_t seconds;           /* its records' time to live, 0 for
                                       the service's own choice */
        int wanted;                 /* asked for since the last begin */
        long refused;               /* why it was last refused, or 0 */
        void *reference;            /* the registration, or NULL */
        uint32_t id;
        char advertised[NETMIDI_DISCOVERY_NAME];  /* the name it has on
                                       the network now, once announced */
    } service[NETMIDI_DISCOVERY_SERVICES];
    int count;
    uint64_t last_attempt;
    struct {
        const char *type;           /* what to look for, or NULL */
        void *reference;            /* the search (a find), or NULL */
        uint32_t id;
    } browse[NETMIDI_DISCOVERY_BROWSES];
    int browses;
    int reading;                    /* mdnsd said there are events: read
                                       until there are none */
};

/* Once, before anything else. */
void netmidi_discovery_init(struct netmidi_discovery *discovery);
/* Before the services are asked for again, as when the configuration
 * changed: one asked for again as it was keeps its registration, and the
 * network sees no change; the others are withdrawn at the next poll.
 * Searches end here, and are asked for again. */
void netmidi_discovery_begin(struct netmidi_discovery *discovery);
/* Asks for an instance of type on port to be advertised under name. The
 * strings are copied. Nothing is sent here. */
int netmidi_discovery_add(struct netmidi_discovery *discovery,
                          const char *name, const char *type, uint16_t port);
/* The same with a text record and a time to live for the instance's
 * records. pairs is a key and its value, another key and its value, ...,
 * then NULL: each "key=value" an item of the record (RFC 6763 section 6).
 * Returns -1 when the record does not fit, or dnssd.library is not there
 * to make it. */
int netmidi_discovery_add_text(struct netmidi_discovery *discovery,
                               const char *name, const char *type,
                               uint16_t port, const char *const *pairs,
                               uint32_t seconds);
/* Withdraws what is no longer asked for and registers what is not yet
 * registered. The service may start after the program, or stop and start
 * again with the network, so this is called regularly; it tries at most
 * once in ten seconds. now is in ten-thousandths of a second. Returns the
 * number of services registered now, -1 where there is no service to
 * ask. */
int netmidi_discovery_poll(struct netmidi_discovery *discovery,
                           uint64_t now);
/* Asks for instances of type to be looked for. Like a registration, the
 * search begins at the next poll at which the service answers. Returns
 * the number events of this search carry in their browse field, -1 when
 * there is no room for another. */
int netmidi_discovery_browse(struct netmidi_discovery *discovery,
                             const char *type);
/* The signal mdnsd raises when it has events for us, to wait on with the
 * others; -1 while there is no session. */
int netmidi_discovery_signal(const struct netmidi_discovery *discovery);
/* The next instance that appeared, changed or left, 1, or 0 when there is
 * none waiting. Called until it returns 0, after the signal (or on any
 * turn: without the signal it does nothing). A search is dnssd.library's
 * find: an instance is one name, on whatever links it is, reported as
 * present once its port and an address are known on one of them, again
 * when what it advertises changes, and as gone when it can be reached on
 * none - also when mdnsd ends, which reports every one gone first. Those
 * found past the ones followed are followed when there is room. Our own
 * registrations come back here too (netmidi_discovery_own()). */
int netmidi_discovery_next(struct netmidi_discovery *discovery,
                           struct netmidi_discovered *event);
/* Is name one of ours, as mdnsd announced it? A conflict may have given a
 * service another name than the one asked for ("AROS MIDI (2)"), and then
 * an instance under the name asked for is another host's. */
int netmidi_discovery_own(const struct netmidi_discovery *discovery,
                          const char *name);
/* An address as text: "192.168.1.2", "fe80::1%2" (DNSSD_AddressToText). */
void netmidi_discovery_address_text(const struct DNSSDAddress *address,
                                    char *text, size_t size);
/* Withdraws everything, with the goodbye the service sends for it. */
void netmidi_discovery_close(struct netmidi_discovery *discovery);

#endif
