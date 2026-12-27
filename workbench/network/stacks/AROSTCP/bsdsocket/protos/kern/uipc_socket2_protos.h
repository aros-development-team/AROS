/* Prototypes for functions defined in uipc_socket2.c
 */

void soisconnecting(register struct socket * so);

void soisconnected(register struct socket * so);

void soisdisconnecting(register struct socket * so);

void soisdisconnected(register struct socket * so);

struct socket * sonewconn(struct socket * , int );

void soqinsque(register struct socket * head,
              register struct socket * so,
              int q);

int soqremque(register struct socket * so,
              int q);

void socantsendmore(struct socket * so);

void socantrcvmore(struct socket * so);

struct SocketWaiter;
void sbselqueue(struct sockbuf * sb,
               struct SocketWaiter * w);

int sbwait(struct sockbuf * sb,
           struct SocketBase * cp);

int sb_lock(struct sockbuf * sb,
            struct SocketBase * cp,
            int nowait);

void sowakeup(register struct socket * so,
             register struct sockbuf * sb);

void sorwakeup(struct socket *so);

void sowwakeup(struct socket *so);

void soevent(struct socket *so, u_long event);

int soreserve(register struct socket * so,
              u_long sndcc,
              u_long rcvcc);

int sbreserve(struct sockbuf * sb,
              u_long cc);

int sbreserve_max(struct sockbuf * sb,
                  u_long cc,
                  u_long max);

void sbrelease(struct sockbuf * sb);

void sbappend(struct sockbuf * sb,
             struct mbuf * m);

void sbcheck(register struct sockbuf * sb);

void sbappendrecord(register struct sockbuf * sb,
                   register struct mbuf * m0);

void sbinsertoob(register struct sockbuf * sb,
                register struct mbuf * m0);

int sbappendaddr(register struct sockbuf * sb,
                 struct sockaddr * asa,
                 struct mbuf * m0,
                 struct mbuf * control);

int sbappendcontrol(struct sockbuf * sb,
                    struct mbuf * m0,
                    struct mbuf * control);

struct mbuf * sbcreatecontrol(caddr_t p, int size, int type, int level);
struct mbuf * sbcreatetimestamp(struct socket *so);

void sbcompress(register struct sockbuf * sb,
               register struct mbuf * m,
               register struct mbuf * n);

void sbflush(register struct sockbuf * sb);

void sbdrop(register struct sockbuf * sb,
           register int len);

void sbdroprecord(register struct sockbuf * sb);

/*
 * A socket buffer keeps its last record (sb_lastrecord) and the last mbuf
 * of that record (sb_mbtail), so that appending does not walk the queue.
 * Whatever takes the last mbuf or record off a buffer by hand, as
 * soreceive() does, says so with SB_EMPTY_FIXUP(). With SOCKBUF_DEBUG the
 * two are checked against a walk of the queue wherever they are used or
 * changed.
 */
#define SB_EMPTY_FIXUP(sb) do { \
    if ((sb)->sb_mb == NULL) { \
        (sb)->sb_mbtail = NULL; \
        (sb)->sb_lastrecord = NULL; \
    } \
} while (0)

#ifdef SOCKBUF_DEBUG
void sblastrecordchk(struct sockbuf * sb, const char * where);
void sblastmbufchk(struct sockbuf * sb, const char * where);
#define SBLASTRECORDCHK(sb, where)	sblastrecordchk((sb), (where))
#define SBLASTMBUFCHK(sb, where)	sblastmbufchk((sb), (where))
#else
#define SBLASTRECORDCHK(sb, where)	do { } while (0)
#define SBLASTMBUFCHK(sb, where)	do { } while (0)
#endif

