/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.
*/

#include "discovery.h"
#include "netmidid.h"

#include <stdio.h>
#include <string.h>

#include <exec/libraries.h>
#include <exec/memory.h>
#include <proto/exec.h>
#include <proto/dnssd.h>
#include <dnssd/dnssd.h>

#if NETMIDI_DISCOVERY_SERVICES + NETMIDI_DISCOVERY_BROWSES * \
    (1 + NETMIDI_DISCOVERY_FOLLOW + NETMIDI_DISCOVERY_RESOLVE) > \
    DNSSD_SESSION_OPERATIONS
#error "discovery needs more operations than a session is promised"
#endif

/* The library's calls take their base from this name. */
struct Library *DNSSDBase;

void netmidi_discovery_init(struct netmidi_discovery *discovery)
{
    memset(discovery, 0, sizeof(*discovery));
    /* at once, for the text records the transports give; without it
       nothing is advertised or found */
    discovery->library = OpenLibrary((CONST_STRPTR)DNSSDNAME, DNSSD_VERSION);
    DNSSDBase = discovery->library;
}

static void stop_browses(struct netmidi_discovery *discovery);

void netmidi_discovery_begin(struct netmidi_discovery *discovery)
{
    int i;

    if (!discovery)
        return;
    for (i = 0; i < discovery->count; ++i)
        discovery->service[i].wanted = 0;
    /* a search is asked for anew by the transport that wants it */
    stop_browses(discovery);
    discovery->browses = 0;
    discovery->reading = 0;
    /* what changed is seen to at once */
    discovery->last_attempt = 0;
}

/* Copies text, its end included, when that fits in size bytes. */
static void copy(char *to, const char *text, size_t size)
{
    const char *end = memchr(text, 0, size);

    if (end)
        memcpy(to, text, (size_t)(end - text) + 1);
}

int netmidi_discovery_add_text(struct netmidi_discovery *discovery,
                               const char *name, const char *type,
                               uint16_t port, const char *const *pairs,
                               uint32_t seconds)
{
    uint8_t txt[NETMIDI_DISCOVERY_TEXT];
    ULONG length = 0;
    int i;

    if (!discovery || !name || !type || !*name || !*type || !port ||
        !memchr(name, 0, NETMIDI_DISCOVERY_NAME) ||
        !memchr(type, 0, NETMIDI_DISCOVERY_TYPE))
        return -1;
    if (pairs && pairs[0]) {
        if (!discovery->library)
            return -1;
        DNSSDBase = discovery->library;
        for (i = 0; pairs[i] && pairs[i + 1]; i += 2)
            if (DNSSD_TXTAddItem(txt, &length, sizeof(txt),
                                 (CONST_STRPTR)pairs[i], pairs[i + 1],
                                 strnlen(pairs[i + 1], sizeof(txt))) != DNSSD_OK)
                return -1;
    }
    for (i = 0; i < discovery->count; ++i)
        if (discovery->service[i].port == port &&
            discovery->service[i].seconds == seconds &&
            strcmp(discovery->service[i].name, name) == 0 &&
            strcmp(discovery->service[i].type, type) == 0 &&
            discovery->service[i].txt_length == length &&
            memcmp(discovery->service[i].txt, txt, length) == 0) {
            discovery->service[i].wanted = 1;
            return 0;
        }
    if (discovery->count == NETMIDI_DISCOVERY_SERVICES)
        return -1;
    memset(&discovery->service[discovery->count], 0,
           sizeof(discovery->service[0]));
    copy(discovery->service[discovery->count].name, name,
         NETMIDI_DISCOVERY_NAME);
    copy(discovery->service[discovery->count].type, type,
         NETMIDI_DISCOVERY_TYPE);
    memcpy(discovery->service[discovery->count].txt, txt, length);
    discovery->service[discovery->count].txt_length = length;
    discovery->service[discovery->count].port = port;
    discovery->service[discovery->count].seconds = seconds;
    discovery->service[discovery->count].wanted = 1;
    ++discovery->count;
    return 0;
}

int netmidi_discovery_add(struct netmidi_discovery *discovery,
                          const char *name, const char *type, uint16_t port)
{
    return netmidi_discovery_add_text(discovery, name, type, port, NULL, 0);
}

int netmidi_discovery_browse(struct netmidi_discovery *discovery,
                             const char *type)
{
    if (!discovery || !type ||
        discovery->browses == NETMIDI_DISCOVERY_BROWSES)
        return -1;
    discovery->browse[discovery->browses].type = type;
    return discovery->browses++;
}

/* The service went away, or restarted: what it held for us went with it,
 * and is asked for again at the next poll. */
static void forget(struct netmidi_discovery *discovery)
{
    int i;

    if (discovery->session)
        DNSSD_CloseSession(discovery->session);   /* the handles with it */
    discovery->session = NULL;
    for (i = 0; i < discovery->count; ++i)
        discovery->service[i].reference = NULL;
    for (i = 0; i < discovery->browses; ++i)
        discovery->browse[i].reference = NULL;
    discovery->reading = 0;
}

/* What is no longer asked for is withdrawn, with its goodbye. */
static void withdraw_unwanted(struct netmidi_discovery *discovery)
{
    int i, kept = 0;

    for (i = 0; i < discovery->count; ++i) {
        if (!discovery->service[i].wanted) {
            if (discovery->service[i].reference && discovery->session)
                DNSSD_Cancel(discovery->service[i].reference);
            continue;
        }
        if (kept != i)
            discovery->service[kept] = discovery->service[i];
        ++kept;
    }
    discovery->count = kept;
}

static const char *refusal(long result)
{
    switch (result) {
    case DNSSD_ERR_EXISTS:
        return "this machine already advertises that name";
    case DNSSD_ERR_BADNAME:
    case DNSSD_ERR_BADPARAM:
        return "the name is not one DNS label of at most 63 bytes";
    case DNSSD_ERR_NOMEM:
        return "the mDNS service is out of memory";
    case DNSSD_ERR_BUSY:
        return "the mDNS service has too much to do";
    default:
        return "the mDNS service refused it";
    }
}

/* A session with mdnsd, and whether it is still the one that has it. */
static int session(struct netmidi_discovery *discovery)
{
    ULONG incarnation = 0;

    if (discovery->session) {
        if (DNSSD_GetStatus(DNSSD_Status_Incarnation, (IPTR)&incarnation,
                            TAG_DONE) == DNSSD_OK &&
            incarnation == discovery->incarnation)
            return 1;
        /* mdnsd ended, or is another now: the session is read to its end
           first (netmidi_discovery_next), which reports what the searches
           had found as gone, and then let go; a new one at the next poll */
        discovery->reading = 1;
        discovery->last_attempt = 0;
        return 0;
    }
    if (!discovery->port) {
        discovery->port = CreateMsgPort();
        if (!discovery->port)
            return 0;
    }
    if (DNSSD_OpenSessionA((DNSSDSessionRef *)&discovery->session,
                           discovery->port, NULL) != DNSSD_OK) {
        discovery->session = NULL;
        return 0;                   /* mdnsd is not running, yet */
    }
    if (DNSSD_GetStatus(DNSSD_Status_Incarnation, (IPTR)&incarnation,
                        TAG_DONE) != DNSSD_OK) {
        forget(discovery);
        return 0;
    }
    discovery->incarnation = incarnation;
    return 1;
}

int netmidi_discovery_poll(struct netmidi_discovery *discovery, uint64_t now)
{
    int registered = 0;
    int pending = 0;
    int i;

    if (!discovery)
        return -1;
    withdraw_unwanted(discovery);
    for (i = 0; i < discovery->count; ++i) {
        if (discovery->service[i].reference)
            ++registered;
        else
            ++pending;
    }
    for (i = 0; i < discovery->browses; ++i)
        if (!discovery->browse[i].reference)
            ++pending;
    if (!discovery->count && !pending)
        return 0;
    if (discovery->last_attempt && now - discovery->last_attempt < 100000)
        return registered;
    discovery->last_attempt = now ? now : 1;

    /* dnssd.library may be installed after netmidid started */
    if (!discovery->library) {
        discovery->library = OpenLibrary((CONST_STRPTR)DNSSDNAME, DNSSD_VERSION);
        DNSSDBase = discovery->library;
        if (!discovery->library)
            return -1;
    }
    DNSSDBase = discovery->library;
    /* A registration made is no proof that mdnsd is still the process that
       took it: one restarted between polls has another incarnation, and
       the services are registered again. Once in ten seconds at most. */
    if (!session(discovery))
        return 0;
    registered = 0;
    for (i = 0; i < discovery->count; ++i) {
        size_t length = discovery->service[i].txt_length;
        struct TagItem tags[] = {
            { TAG_IGNORE, (IPTR)discovery->service[i].txt },
            { TAG_IGNORE, (IPTR)length },
            { TAG_IGNORE, 0 },
            { TAG_DONE, 0 }
        };
        LONG result;

        if (discovery->service[i].reference) {
            ++registered;
            continue;
        }
        if (length) {
            tags[0].ti_Tag = DNSSD_TXT;
            tags[1].ti_Tag = DNSSD_TXTLength;
        }
        if (discovery->service[i].seconds) {
            tags[2].ti_Tag = DNSSD_TimeToLive;
            tags[2].ti_Data = (IPTR)discovery->service[i].seconds;
        }
        result = DNSSD_RegisterA(discovery->session,
                                 (CONST_STRPTR)discovery->service[i].name,
                                 (CONST_STRPTR)discovery->service[i].type,
                                 discovery->service[i].port,
                                 (DNSSDOperationRef *)
                                     &discovery->service[i].reference, tags);
        if (result != DNSSD_OK)
            discovery->service[i].reference = NULL;
        if (discovery->service[i].reference) {
            discovery->service[i].refused = 0;
            discovery->service[i].id =
                DNSSD_OperationID(discovery->service[i].reference);
            discovery->service[i].advertised[0] = 0;
            ++registered;
        } else if (result == DNSSD_ERR_NOENGINE || result == DNSSD_ERR_STALE) {
            forget(discovery);
            return 0;
        } else if (result != discovery->service[i].refused) {
            /* said once for each reason, not at every attempt */
            discovery->service[i].refused = result;
            fprintf(stderr, TAG "\"%s\" (%s) is not advertised: %s\n",
                    discovery->service[i].name, discovery->service[i].type,
                    refusal(result));
        }
    }
    for (i = 0; i < discovery->browses; ++i) {
        LONG result;

        if (discovery->browse[i].reference)
            continue;
        result = DNSSD_Find(discovery->session,
                            (CONST_STRPTR)discovery->browse[i].type,
                            (DNSSDOperationRef *)&discovery->browse[i].reference,
                            DNSSD_FindFollow, NETMIDI_DISCOVERY_FOLLOW,
                            DNSSD_FindResolve, NETMIDI_DISCOVERY_RESOLVE,
                            TAG_DONE);
        if (result != DNSSD_OK) {
            discovery->browse[i].reference = NULL;
            if (result == DNSSD_ERR_NOENGINE || result == DNSSD_ERR_STALE) {
                forget(discovery);
                return 0;
            }
            continue;
        }
        discovery->browse[i].id =
            DNSSD_OperationID(discovery->browse[i].reference);
    }
    return registered;
}

/* The searches end. */
static void stop_browses(struct netmidi_discovery *discovery)
{
    int i;

    if (discovery->library)
        DNSSDBase = discovery->library;
    for (i = 0; i < discovery->browses; ++i) {
        if (discovery->browse[i].reference && discovery->session)
            DNSSD_Cancel(discovery->browse[i].reference);
        discovery->browse[i].reference = NULL;
    }
    discovery->reading = 0;
}

/* What a find says of an instance: every address, its port and the
 * endpoint name of its TXT record. */
static void describe(int browse, const struct DNSSDEvent *event,
                     struct netmidi_discovered *seen)
{
    const struct DNSSDAddress *a = (const struct DNSSDAddress *)
        ((const UBYTE *)event + event->de_Addresses.dr_Offset);
    ULONG length = event->de_Instance.dr_Size;
    LONG value;
    int pass;
    ULONG k;

    memset(seen, 0, sizeof(*seen));
    if (length > sizeof(seen->name) - 1)
        length = sizeof(seen->name) - 1;
    memcpy(seen->name, (const UBYTE *)event + event->de_Instance.dr_Offset,
           length);
    seen->browse = browse;
    seen->port = event->de_Port;
    seen->present = !(event->de_Flags & DNSSD_EVENTF_REMOVED);
    /* IPv4 first */
    for (pass = 0; pass < 2; ++pass)
        for (k = 0; k < event->de_AddressCount &&
                    seen->address_count < NETMIDI_DISCOVERY_ADDRESSES; ++k)
            if ((a[k].da_Family == DNSSD_FAMILY_IPV4) == (pass == 0))
                seen->addresses[seen->address_count++] = a[k];
    /* the transports speak IPv4: its first one, in host order */
    if (seen->address_count &&
        seen->addresses[0].da_Family == DNSSD_FAMILY_IPV4)
        seen->address = ((uint32_t)seen->addresses[0].da_Bytes[0] << 24) |
                        ((uint32_t)seen->addresses[0].da_Bytes[1] << 16) |
                        ((uint32_t)seen->addresses[0].da_Bytes[2] << 8) |
                        seen->addresses[0].da_Bytes[3];
    /* a string: the value cut to fit, its end after it */
    value = DNSSD_TXTValue((const UBYTE *)event + event->de_TXT.dr_Offset,
                           event->de_TXT.dr_Size,
                           (CONST_STRPTR)"UMPEndpointName", seen->endpoint,
                           sizeof(seen->endpoint) - 1);
    if (value < 0)
        value = 0;
    if (value > (LONG)sizeof(seen->endpoint) - 1)
        value = sizeof(seen->endpoint) - 1;
    seen->endpoint[value] = 0;
}

/* An event of one of our registrations: the name it has on the network,
   or its end (another host has the name of a host it stands in for).
   0: nothing to report. */
static int registration_event(struct netmidi_discovery *discovery, int i,
                              const struct DNSSDEvent *event)
{
    if (event->de_Kind == DNSSD_EVENT_REGISTERED) {
        ULONG length = event->de_Instance.dr_Size;

        if (length < NETMIDI_DISCOVERY_NAME) {
            memcpy(discovery->service[i].advertised,
                   (const UBYTE *)event + event->de_Instance.dr_Offset, length);
            discovery->service[i].advertised[length] = 0;
            if (strcmp(discovery->service[i].advertised,
                       discovery->service[i].name) != 0)
                printf("%s\"%s\" (%s) is advertised as \"%s\": another "
                       "machine has the name\n", TAG, discovery->service[i].name,
                       discovery->service[i].type,
                       discovery->service[i].advertised);
        }
    } else if (event->de_Kind == DNSSD_EVENT_END) {
        /* registered again at the next poll, and why said once */
        DNSSD_Cancel(discovery->service[i].reference);
        discovery->service[i].reference = NULL;
        discovery->service[i].advertised[0] = 0;
        if (event->de_Result != discovery->service[i].refused) {
            discovery->service[i].refused = event->de_Result;
            fprintf(stderr, "%s\"%s\" (%s) is no longer advertised: %s\n",
                    TAG, discovery->service[i].name, discovery->service[i].type,
                    refusal(event->de_Result));
        }
        discovery->last_attempt = 0;
    }
    return 0;
}

/* One event of the session: 1 with *seen to report, 0 for nothing. */
static int take(struct netmidi_discovery *discovery,
                const struct DNSSDEvent *event,
                struct netmidi_discovered *seen)
{
    int i;

    for (i = 0; i < discovery->count; ++i)
        if (discovery->service[i].reference &&
            event->de_Operation == discovery->service[i].id)
            return registration_event(discovery, i, event);
    for (i = 0; i < discovery->browses; ++i) {
        if (!discovery->browse[i].reference ||
            event->de_Operation != discovery->browse[i].id)
            continue;
        if (event->de_Kind == DNSSD_EVENT_FOUND) {
            describe(i, event, seen);
            return 1;
        }
        if (event->de_Kind == DNSSD_EVENT_END) {
            /* begun again at the next poll */
            DNSSD_Cancel(discovery->browse[i].reference);
            discovery->browse[i].reference = NULL;
            discovery->last_attempt = 0;
        }
        return 0;
    }
    return 0;
}

int netmidi_discovery_signal(const struct netmidi_discovery *discovery)
{
    if (!discovery || !discovery->session || !discovery->port)
        return -1;
    return ((const struct MsgPort *)discovery->port)->mp_SigBit;
}

int netmidi_discovery_own(const struct netmidi_discovery *discovery,
                          const char *name)
{
    int i;

    if (!discovery || !name)
        return 0;
    /* only a name mdnsd has announced: it puts our instance in its cache
       as it announces it, with DNSSD_EVENT_REGISTERED, so no browse finds
       it before; another host's instance under the name we asked for (the
       one that made ours "Name (2)") is a peer */
    for (i = 0; i < discovery->count; ++i)
        if (discovery->service[i].advertised[0] &&
            strcmp(name, discovery->service[i].advertised) == 0)
            return 1;
    return 0;
}

void netmidi_discovery_address_text(const struct DNSSDAddress *address,
                                    char *text, size_t size)
{
    if (!size)
        return;
    text[0] = 0;
    if (DNSSDBase)
        DNSSD_AddressToText(address, (STRPTR)text, (ULONG)size);
}

int netmidi_discovery_next(struct netmidi_discovery *discovery,
                           struct netmidi_discovered *seen)
{
    if (!discovery || !seen || !discovery->library || !discovery->session)
        return 0;
    /* only when mdnsd said there are events: the session's message (the
       library's, taken off our port, never replied) */
    if (!discovery->reading) {
        if (!GetMsg((struct MsgPort *)discovery->port))
            return 0;
        discovery->reading = 1;
    }
    DNSSDBase = discovery->library;
    for (;;) {
        /* as large as an event can be (a TXT of 8900 bytes and the names),
           off the stack: netmidid has one task */
        static union {
            struct DNSSDEvent event;
            UBYTE bytes[16384];
        } buffer;
        ULONG size = sizeof(buffer);
        LONG result = DNSSD_ReadEvent(discovery->session, &buffer.event,
                                      &size);

        if (result == DNSSD_OK) {
            /* a LOST (events dropped) is the searches' to mend, and they
               do it themselves */
            if (take(discovery, &buffer.event, seen))
                return 1;
            continue;
        }
        if (result == DNSSD_ERR_STALE || result == DNSSD_ERR_NOENGINE) {
            /* mdnsd ended: what it held for us is gone, and is asked for
               again when it is back */
            forget(discovery);
            discovery->last_attempt = 0;
        } else if (result != DNSSD_ERR_EMPTY) {
            /* DNSSD_ERR_NOMEM and the like: the notification is lent again
               only on EMPTY, so the next periodic turn reads again */
            return 0;
        }
        /* DNSSD_ERR_EMPTY: the session's port is told of the next one */
        break;
    }
    discovery->reading = 0;
    return 0;
}

void netmidi_discovery_close(struct netmidi_discovery *discovery)
{
    if (!discovery)
        return;
    if (discovery->library) {
        DNSSDBase = discovery->library;
        /* the session's end withdraws the services, with their goodbyes,
           and ends the searches */
        forget(discovery);
        if (discovery->port)
            DeleteMsgPort((struct MsgPort *)discovery->port);
        CloseLibrary(discovery->library);
    }
    memset(discovery, 0, sizeof(*discovery));
    DNSSDBase = NULL;
}
