/* config.h for macbox: native 68k Linux build of the Basilisk II core.
 * Hand-written stand-in for the autoconf header. */
#define ENABLE_NATIVE_M68K 1
#define WORDS_BIGENDIAN 1
#define SIZEOF_SHORT 2
#define SIZEOF_INT 4
#define SIZEOF_LONG 4
#define SIZEOF_LONG_LONG 8
#define SIZEOF_VOID_P 4
#define SIZEOF_FLOAT 4
#define SIZEOF_DOUBLE 8
#define SIZEOF_LONG_DOUBLE 12
#define HAVE_UNISTD_H 1
#define HAVE_FCNTL_H 1
#define HAVE_SYS_STAT_H 1
#define HAVE_SYS_TIME_H 1
#define TIME_WITH_SYS_TIME 1
#define HAVE_SYS_IOCTL_H 1
#define HAVE_SYS_MMAN_H 1
#define HAVE_DIRENT_H 1
#define HAVE_STRINGS_H 1
#define HAVE_PTHREADS 1
#define HAVE_CLOCK_GETTIME 1
#define HAVE_NANOSLEEP 1
#define HAVE_LOFF_T 1
#define HAVE_CADDR_T 1
#define HAVE_STRDUP 1
#define HAVE_STRERROR 1
#define HAVE_FSYNC 1
#define HAVE_SIGACTION 1
#define STDC_HEADERS 1
#define FPU_IEEE 1

/* Networking: Unix/ether_unix.cpp with Basilisk's built-in slirp NAT
 * ("ether slirp" pref). ../../third_party/basilisk/src/slirp is plain C and
 * takes the rest of its settings from SLIRP_DEFS in the Makefile. */
#define HAVE_SLIRP 1
#define HAVE_POLL 1
#define HAVE_SYS_POLL_H 1
#define HAVE_PTHREAD_CANCEL 1
#define HAVE_PTHREAD_TESTCANCEL 1
